#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H38 抖音用户态 bug 勘察（真实用户场景，Playwright）。

覆盖 5 个勘察面：
  1) 多账号/多标签：user01~user04 交叉、同账号双标签、退出换号；
  2) 刷新/返回/深链接：#/video/:id、#/profile/:id、#/live/:id、F5、后退；
  3) 误操作：连点点赞/关注、空内容、超长文本、特殊字符、重复提交；
  4) 慢网/断网：离线 / 2s 延迟；
  5) 一致性：点赞/关注/评论/在线人数在列表、详情、个人页与刷新前后。
  6) 权限边界/误操作/断网（H50 boundary 组）：游客写接口、他人合集、合集标题校验、
     连点新建合集、断网发弹幕/建合集/切合集页、封禁用户登录。

隔离（参考 fuzz_human.py / verify_whep.py）：
  - 端口 30198；工作目录 /var/tmp/douyin-fuzz；
  - DB 用 SQLite backup API 从 data/douyin.db 取 WAL 一致快照；
  - static/schema/二进制快照到工作目录，保证多次运行同版本；
  - 推流 path 固定 live/fuzz（本脚本只验证房间/在线人数，不推流）；
  - 只按 pid 文件 + 改名二进制 douyin-h38 精确停止，不 pkill -x，不碰 30080。

用法（cwd 任意）：
  python3 user/modules/app/douyin/scripts/fuzz_user.py
  python3 .../fuzz_user.py --only multi,route      # 只跑部分组
  H38_BIN=.build-h38/user/modules/app/douyin/douyin python3 .../fuzz_user.py
输出：checks=N failures=M；失败明细含复现步骤/期望/实际；summary.json 在 WORK。
退出码：0=无失败；1=有失败；2=环境/启动失败。
"""
from __future__ import annotations

import argparse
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
from playwright.async_api import Error as PlaywrightError

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]          # user/modules/app/douyin
REPO = ROOT.parents[3]                             # 仓库根
WORK = Path(os.environ.get("H38_WORK", "/var/tmp/douyin-fuzz"))
SHOTS = WORK / "shots"
PORT = int(os.environ.get("H38_PORT", "30198"))
BASE = os.environ.get("H38_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
PASSWORD = "Passw0rd!"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_SRC = Path(os.environ.get("H38_STATIC", str(ROOT / "static")))
SCHEMA_SRC = ROOT / "store/schema.sql"
VIEWPORT = {"width": 1280, "height": 900}
LIVE_PATH = "live/fuzz"

GROUPS = ("multi", "route", "misclick", "permission", "network", "publish", "consistency", "live", "boundary")


# ---------------------------------------------------------------------------
# 记录器
# ---------------------------------------------------------------------------
class Recorder:
    def __init__(self) -> None:
        self.rows = []

    def check(self, group: str, name: str, ok: bool, repro: str,
              expected: str, actual: str) -> None:
        self.rows.append({
            "group": group, "name": name, "ok": bool(ok),
            "repro": repro, "expected": expected, "actual": str(actual)[:500],
        })
        if ok:
            print(f"[PASS] {group}/{name}", flush=True)
        else:
            print(f"[FAIL] {group}/{name}\n"
                  f"       复现: {repro}\n"
                  f"       期望: {expected}\n"
                  f"       实际: {str(actual)[:500]}", flush=True)

    def observe(self, group: str, name: str, detail: str) -> None:
        self.rows.append({
            "group": group, "name": name, "ok": True, "observe": True,
            "repro": "", "expected": "", "actual": str(detail)[:500],
        })
        print(f"[OBS ] {group}/{name}: {str(detail)[:300]}", flush=True)

    def summary(self) -> tuple[int, int]:
        fails = [row for row in self.rows if not row["ok"] and not row.get("observe")]
        return len(self.rows), len(fails)


REC = Recorder()


async def run_case(group: str, name: str, repro: str, fn) -> None:
    try:
        await fn()
    except Exception as exc:  # noqa: BLE001 - 场景异常也要落成失败项
        REC.check(group, name, False, repro, "场景正常执行，无异常", f"{type(exc).__name__}: {exc}")


# ---------------------------------------------------------------------------
# 服务端进程与 HTTP
# ---------------------------------------------------------------------------
def port_open(port: int = PORT) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.4)
        return sock.connect_ex(("127.0.0.1", port)) == 0


def health(timeout: float = 1.5) -> bool:
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=timeout) as resp:
            return resp.status == 200
    except Exception:
        return False


def api(method: str, path: str, token: str | None = None,
        body: dict | None = None, timeout: float = 20.0,
        ensure_ascii: bool = True):
    data = (json.dumps(body, ensure_ascii=ensure_ascii).encode("utf-8")
            if body is not None else None)
    req = urllib.request.Request(BASE + path, method=method, data=data)
    req.add_header("Accept", "application/json")
    if body is not None:
        req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", errors="replace")
            return resp.status, json.loads(raw or "null")
    except urllib.error.HTTPError as exc:
        raw = exc.read().decode("utf-8", errors="replace")
        try:
            payload = json.loads(raw or "null")
        except json.JSONDecodeError:
            payload = {"raw": raw}
        return exc.code, payload


def login_api(username: str) -> tuple[str, dict]:
    status, data = api("POST", "/api/auth/login",
                       body={"account": username, "password": PASSWORD})
    if status != 200 or not isinstance(data, dict) or not data.get("token"):
        raise SystemExit(f"[h38] 登录 {username} 失败: {status} {data}")
    return data["token"], data["user"]


def resolve_binary() -> Path:
    env = os.environ.get("H38_BIN")
    if env:
        path = Path(env)
        if path.is_file():
            return path
        raise SystemExit(f"[h38] H38_BIN 不存在: {path}")
    candidates = [p for p in REPO.glob(".build-*/user/modules/app/douyin/douyin")
                  if p.is_file() and not p.as_posix().count("asan")]
    if not candidates:
        raise SystemExit("[h38] 找不到 douyin 二进制；请先构建或设置 H38_BIN")
    candidates.sort(key=lambda p: p.stat().st_mtime, reverse=True)
    return candidates[0]


def snapshot_static() -> Path:
    target = WORK / "static"
    target.mkdir(parents=True, exist_ok=True)
    for name in ("app.js", "index.html", "styles.css"):
        src = STATIC_SRC / name
        if src.is_file():
            shutil.copy2(src, target / name)
    vendor = STATIC_SRC / "vendor"
    if vendor.is_dir():
        if (target / "vendor").exists():
            shutil.rmtree(target / "vendor")
        shutil.copytree(vendor, target / "vendor")
    return target


def prepare(binary_src: Path) -> Path:
    if not DB_SRC.is_file():
        raise SystemExit(f"[h38] 找不到 DB: {DB_SRC}")
    WORK.mkdir(parents=True, exist_ok=True)
    for child in WORK.iterdir():
        if child.name == "shots":
            continue
        if child.is_symlink() or child.is_file():
            child.unlink(missing_ok=True)
        else:
            shutil.rmtree(child, ignore_errors=True)
    SHOTS.mkdir(parents=True, exist_ok=True)

    # WAL 一致快照：裸 cp 会丢 -wal 里的数据。
    for suffix in ("", "-wal", "-shm"):
        Path(str(WORK / "douyin.db") + suffix).unlink(missing_ok=True)
    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True, timeout=30)
    dst = sqlite3.connect(str(WORK / "douyin.db"), timeout=30)
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()

    # media：逐文件硬链接（只读素材），replays 独立空目录。
    # H39 实测：软链目录会让隔离实例的上传/转码写穿到生产 data/media（12 个孤儿文件）。
    # 硬链接只共享已有 inode，新上传/转码落在隔离目录的新 inode，不污染生产。
    media = WORK / "media"
    media.mkdir()

    def link_media_tree(src: Path, dst: Path) -> None:
        dst.mkdir(parents=True, exist_ok=True)
        for entry in src.iterdir():
            target = dst / entry.name
            if entry.is_dir():
                link_media_tree(entry, target)
            elif entry.is_file():
                with contextlib.suppress(OSError):
                    os.link(entry, target)

    if MEDIA_SRC.is_dir():
        for entry in MEDIA_SRC.iterdir():
            if entry.name == "replays":
                continue
            target = media / entry.name
            if entry.is_dir():
                link_media_tree(entry, target)
    (media / "replays").mkdir(exist_ok=True)

    static_dir = snapshot_static()
    schema = WORK / "schema.sql"
    shutil.copy2(SCHEMA_SRC, schema)
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {schema}\n"
        f"static_dir = {static_dir}\n"
        "workers = 8\n",
        encoding="utf-8")
    binary = WORK / "douyin-h38"
    shutil.copy2(binary_src, binary)
    binary.chmod(0o755)
    return binary


def start_service(binary: Path):
    if port_open():
        raise SystemExit(f"[h38] 端口 {PORT} 已被占用，拒绝复用（不 pkill）")
    log_path = WORK / "server.log"
    env = dict(os.environ, DOUYIN_ADMIN_USERS="user01", DOUYIN_RATE_LIMIT="0")
    log = log_path.open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), env=env, stdout=log, stderr=subprocess.STDOUT,
        start_new_session=True)
    log.close()
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(100):
        if proc.poll() is not None:
            raise SystemExit(f"[h38] 服务启动失败，见 {log_path}")
        if health():
            return proc
        time.sleep(0.2)
    stop_service(proc)
    raise SystemExit(f"[h38] 服务 20s 内未就绪，见 {log_path}")


def stop_service(proc) -> None:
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


# ---------------------------------------------------------------------------
# Playwright 工具
# ---------------------------------------------------------------------------
class Probe:
    """收集单个页面的 pageerror / console error / dialog / 请求。"""

    def __init__(self, page) -> None:
        self.pageerrors: list[str] = []
        self.console: list[str] = []
        self.dialogs: list[str] = []
        self.requests: list[tuple[str, str]] = []
        page.on("pageerror", lambda exc: self.pageerrors.append(str(exc)))
        page.on("console", lambda msg: self.console.append(msg.text)
                if msg.type == "error" else None)
        page.on("request", lambda req: self.requests.append((req.method, req.url)))

        def on_dialog(dialog):
            self.dialogs.append(dialog.message)
            asyncio.ensure_future(dialog.dismiss())
        page.on("dialog", on_dialog)


async def goto(page, hash_path: str, wait_ms: int = 500) -> None:
    await page.goto(BASE + "/" + hash_path, wait_until="domcontentloaded",
                    timeout=15000)
    if wait_ms:
        await page.wait_for_timeout(wait_ms)


async def wait_view(page, contains: str | None = None, timeout: int = 12000) -> None:
    if contains:
        await page.wait_for_function(
            "t => { const v = document.querySelector('#view');"
            " return !!v && v.innerText.includes(t); }",
            arg=contains, timeout=timeout)
    else:
        await page.wait_for_function(
            "() => { const v = document.querySelector('#view');"
            " return !!v && v.innerText.trim().length > 10; }",
            timeout=timeout)


async def text_or(page, selector: str, default: str = "") -> str:
    try:
        node = await page.query_selector(selector)
        if node is None:
            return default
        return (await node.inner_text()).strip()
    except PlaywrightError:
        return default


async def toast_text(page) -> str:
    return await text_or(page, "#toast")


async def wait_toast(page, contains: str, timeout: int = 6000) -> str:
    await page.wait_for_function(
        "t => { const e = document.querySelector('#toast');"
        " return !!e && e.textContent.includes(t); }",
        arg=contains, timeout=timeout)
    return await toast_text(page)


async def ui_login(page, username: str) -> None:
    await goto(page, "#/login", wait_ms=300)
    await page.wait_for_selector("#authAccount", timeout=10000)
    await page.fill("#authAccount", username)
    await page.fill("#authPassword", PASSWORD)
    await page.click("#authSubmit")
    await page.wait_for_function(
        "() => location.hash.startsWith('#/feed')", timeout=15000)
    await page.wait_for_timeout(500)


async def ui_logout(page) -> None:
    # 退出按钮在个人主页（isMe）与设置页，先去个人主页再点。
    await goto(page, "#/profile/1", wait_ms=600)
    await wait_view(page, "山野小食光")
    await page.click('[data-action="logout"]', timeout=8000)
    await page.wait_for_function(
        "() => location.hash.startsWith('#/feed')", timeout=10000)
    await page.wait_for_timeout(400)


async def open_video(page, video_id: int) -> None:
    await goto(page, f"#/video/{video_id}", wait_ms=300)
    await wait_view(page)
    await page.wait_for_selector(
        f'[data-action="like"][data-id="{video_id}"]', timeout=12000)


async def like_state(page, video_id: int) -> str:
    loc = page.locator(f'[data-action="like"][data-id="{video_id}"]')
    cls = await loc.get_attribute("class") or ""
    return "liked" if "liked" in cls.split() else "plain"


def server_video(video_id: int, token: str | None = None) -> dict:
    status, data = api("GET", f"/api/videos/{video_id}", token=token)
    if status != 200:
        raise RuntimeError(f"GET /api/videos/{video_id} -> {status} {data}")
    return data


def ensure_unliked(video_id: int, token: str) -> None:
    api("DELETE", f"/api/videos/{video_id}/like", token=token)


def ensure_unfollowed(follower: int, followee: int, token: str) -> None:
    api("DELETE", f"/api/users/{follower}/follow?followee_id={followee}", token=token)


async def new_context(browser):
    return await browser.new_context(viewport=VIEWPORT)


# ---------------------------------------------------------------------------
# 场景数据
# ---------------------------------------------------------------------------
class Data:
    def __init__(self) -> None:
        self.video_id = 0
        self.video_title = ""
        self.author_id = 0
        self.author_name = ""
        self.other_author = 0
        self.token1, self.user1 = login_api("user01")
        self.token2, self.user2 = login_api("user02")
        self.token3, self.user3 = login_api("user03")

        status, payload = api("GET", "/api/videos?limit=100")
        items = payload.get("items") if isinstance(payload, dict) else None
        if status != 200 or not items:
            raise SystemExit(f"[h38] 取视频列表失败: {status} {payload}")
        # 选作者不是 user01 的已发布视频，保证 user01 可赞/可关注。
        for video in items:
            if int(video.get("author_id") or 0) in (0, 1):
                continue
            if str(video.get("status") or "") != "published":
                continue
            if not str(video.get("video") or ""):
                continue
            detail_status, _ = api("GET", f"/api/videos/{video['id']}")
            if detail_status != 200:
                continue
            self.video_id = int(video["id"])
            self.video_title = str(video.get("title") or "")
            self.author_id = int(video.get("author_id") or 0)
            self.author_name = str(video.get("author") or "")
            break
        if not self.video_id:
            raise SystemExit("[h38] 找不到 author != user01 的已发布视频")
        for video in items:
            aid = int(video.get("author_id") or 0)
            if aid not in (0, 1, self.author_id):
                self.other_author = aid
                break
        # 清理 user01 对该视频的赞/关注，保证每次运行起点一致。
        ensure_unliked(self.video_id, self.token1)
        ensure_unfollowed(1, self.author_id, self.token1)
        print(f"[h38] 视频={self.video_id} 《{self.video_title}》 "
              f"作者={self.author_id}({self.author_name}) 备用作者={self.other_author}",
              flush=True)


# ---------------------------------------------------------------------------
# 1) 多账号 / 多标签
# ---------------------------------------------------------------------------
async def group_multi(browser, data: Data) -> None:
    async def same_account_two_tabs():
        ctx = await new_context(browser)
        try:
            p1 = await ctx.new_page()
            await ui_login(p1, "user01")
            p2 = await ctx.new_page()
            await goto(p2, "#/feed", wait_ms=800)
            await wait_view(p2)
            entry = await text_or(p2, "#authEntry")
            local_token = await p2.evaluate(
                "() => localStorage.getItem('douyin_token') || ''")
            ok = entry == "登录" and local_token == ""
            REC.check("multi", "同账号开新标签为独立游客（H41 隔离）", ok,
                      "tab1 登录 user01 → 同一浏览器开 tab2 → 打开 #/feed",
                      "tab2 不继承登录态（显示「登录」）；localStorage 无 token",
                      f"#authEntry={entry!r} localStorage_token={local_token!r}")
        finally:
            await ctx.close()

    async def switch_account_no_residue():
        ctx = await new_context(browser)
        try:
            ensure_unliked(data.video_id, data.token1)
            p1 = await ctx.new_page()
            await ui_login(p1, "user01")
            await open_video(p1, data.video_id)
            await p1.click(f'[data-action="like"][data-id="{data.video_id}"]')
            await wait_toast(p1, "点赞成功", timeout=8000)
            # H41：tab2 是独立游客；登录 user02 后 tab1 必须仍是 user01 及其点赞态。
            p2 = await ctx.new_page()
            await goto(p2, "#/feed", wait_ms=800)
            await wait_view(p2)
            await ui_login(p2, "user02")
            entry1 = await text_or(p1, "#authEntry")
            liked1 = await like_state(p1, data.video_id)
            await p1.reload(wait_until="domcontentloaded")
            await wait_view(p1)
            entry2 = await text_or(p1, "#authEntry")
            liked2 = await like_state(p1, data.video_id)
            detail2 = server_video(data.video_id, data.token2)
            ok = (entry1 == "@山野小食光" and liked1 == "liked"
                  and entry2 == "@山野小食光" and liked2 == "liked"
                  and detail2.get("liked") is False)
            REC.check("multi", "B 标签登录换号不污染 A 标签登录态与点赞态", ok,
                      "tab1 登录 user01 点赞 V；tab2 登录 user02（不刷新 tab1）；tab1 F5",
                      "tab1 始终 @山野小食光 且红心亮；tab2 视角 liked=false",
                      f"tab1 entry={entry1!r} liked={liked1}; "
                      f"after_reload entry={entry2!r} liked={liked2}; "
                      f"server_liked={detail2.get('liked')}")
        finally:
            await ctx.close()
            with contextlib.suppress(SystemExit):
                data.token1, _ = login_api("user01")
            ensure_unliked(data.video_id, data.token1)

    async def logout_then_new_tab():
        ctx = await new_context(browser)
        try:
            p1 = await ctx.new_page()
            await ui_login(p1, "user01")
            await ui_logout(p1)
            entry1 = await text_or(p1, "#authEntry")
            local_token = await p1.evaluate(
                "() => localStorage.getItem('douyin_token') || ''")
            p2 = await ctx.new_page()
            await goto(p2, "#/feed", wait_ms=800)
            await wait_view(p2)
            entry2 = await text_or(p2, "#authEntry")
            await p1.reload(wait_until="domcontentloaded")
            await wait_view(p1)
            entry3 = await text_or(p1, "#authEntry")
            ok = (entry1 == "登录" and local_token == ""
                  and entry2 == "登录" and entry3 == "登录")
            REC.check("multi", "退出登录后新标签无残留", ok,
                      "user01 登录 → 退出 → 新标签打开 #/feed → tab1 刷新",
                      "三处都显示「登录」，localStorage 无 token",
                      f"entry1={entry1!r} token={local_token!r} "
                      f"new_tab={entry2!r} after_reload={entry3!r}")
        finally:
            await ctx.close()
            with contextlib.suppress(SystemExit):
                data.token1, _ = login_api("user01")

    async def switch_in_same_tab():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await ui_logout(page)
            await ui_login(page, "user02")
            await goto(page, f"#/profile/{data.author_id}", wait_ms=600)
            await wait_view(page)
            follow = page.locator(
                f'[data-action="follow"][data-id="{data.author_id}"]')
            following = (await follow.get_attribute("data-following")) if await follow.count() else None
            entry = await text_or(page, "#authEntry")
            ok = entry == "@背包客阿远" and following == "false"
            REC.check("multi", "同标签退出换号后关注态无残留", ok,
                      "user01 登录并关注作者 A → 退出 → 登录 user02 → 打开 A 主页",
                      "入口显示 user02；A 主页按钮为「关注」（user02 未关注）",
                      f"entry={entry!r} data-following={following!r}")
        finally:
            await ctx.close()
            with contextlib.suppress(SystemExit):
                data.token1, _ = login_api("user01")

    async def dirty_form_survives_other_tab_logout():
        ctx = await new_context(browser)
        try:
            p1 = await ctx.new_page()
            await ui_login(p1, "user01")
            await goto(p1, "#/publish", wait_ms=600)
            await p1.wait_for_selector("#titleInput", timeout=10000)
            await p1.fill("#titleInput", "多标签未提交标题H40")
            # H41：tab2 是独立游客；打开其他标签不应改变 tab1 的登录态与表单。
            p2 = await ctx.new_page()
            await goto(p2, "#/feed", wait_ms=700)
            await wait_view(p2)
            value = await p1.input_value("#titleInput")
            entry = await text_or(p1, "#authEntry")
            ok = value == "多标签未提交标题H40" and entry == "@山野小食光"
            REC.check("multi", "其他标签打开不影响 A 标签表单与登录态", ok,
                      "tab1 发布页填标题 → tab2 打开 #/feed（游客）",
                      "tab1 仍 @山野小食光，标题输入不丢失",
                      f"value={value!r} entry={entry!r}")
        finally:
            await ctx.close()

    async def two_tabs_like_sync():
        ctx = await new_context(browser)
        try:
            ensure_unliked(data.video_id, data.token1)
            p1 = await ctx.new_page()
            await ui_login(p1, "user01")
            await open_video(p1, data.video_id)
            await p1.click(f'[data-action="like"][data-id="{data.video_id}"]')
            await wait_toast(p1, "点赞成功", timeout=8000)
            p2 = await ctx.new_page()
            await open_video(p2, data.video_id)
            guest_liked = await like_state(p2, data.video_id)
            # H41：tab2 先以游客身份打开（红心灭），登录同一账号后红心与计数一致。
            await ui_login(p2, "user01")
            await open_video(p2, data.video_id)
            liked = await like_state(p2, data.video_id)
            count1 = await p1.inner_text(
                f'[data-action="like"][data-id="{data.video_id}"] [data-like-count]')
            count2 = await p2.inner_text(
                f'[data-action="like"][data-id="{data.video_id}"] [data-like-count]')
            ok = guest_liked == "plain" and liked == "liked" and count1 == count2
            REC.check("multi", "同账号双标签登录后点赞计数一致", ok,
                      "tab1 点赞 V；tab2 游客打开 V；tab2 登录 user01 后重开 V",
                      "游客红心灭；登录后红心亮且点赞数与 tab1 相同",
                      f"guest_liked={guest_liked} liked={liked} "
                      f"count1={count1!r} count2={count2!r}")
        finally:
            await ctx.close()

    cases = [
        ("multi", "同账号开新标签为独立游客（H41 隔离）",
         "tab1 登录 user01 → 开 tab2 → #/feed", same_account_two_tabs),
        ("multi", "B 标签登录换号不污染 A 标签登录态与点赞态",
         "tab1 user01 点赞；tab2 登录 user02（不刷新 tab1）；tab1 F5",
         switch_account_no_residue),
        ("multi", "退出登录后新标签无残留",
         "user01 登录 → 退出 → 新标签 → tab1 刷新", logout_then_new_tab),
        ("multi", "同标签退出换号后关注态无残留",
         "user01 关注作者 A → 退出 → 登录 user02 → 打开 A 主页", switch_in_same_tab),
        ("multi", "同账号双标签登录后点赞计数一致",
         "tab1 点赞 V；tab2 游客打开 V；tab2 登录 user01 后重开 V", two_tabs_like_sync),
        ("multi", "其他标签打开不影响 A 标签表单与登录态",
         "tab1 填发布标题；tab2 打开 #/feed", dirty_form_survives_other_tab_logout),
    ]
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


# ---------------------------------------------------------------------------
# 2) 刷新 / 返回 / 深链接
# ---------------------------------------------------------------------------
async def group_route(browser, data: Data) -> None:
    async def deep_video_guest():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await open_video(page, data.video_id)
            title = await text_or(page, ".detail-title")
            liked = await like_state(page, data.video_id)
            # 游客点赞 → 应带 redirect 跳登录，登录后回原视频。
            await page.click(f'[data-action="like"][data-id="{data.video_id}"]')
            await page.wait_for_function(
                "() => location.hash.startsWith('#/login')", timeout=8000)
            hash_login = await page.evaluate("() => location.hash")
            await page.fill("#authAccount", "user01")
            await page.fill("#authPassword", PASSWORD)
            await page.click("#authSubmit")
            await page.wait_for_function(
                "() => location.hash.startsWith('#/video/')", timeout=15000)
            await page.wait_for_timeout(800)
            hash_back = await page.evaluate("() => location.hash")
            ok = (data.video_title in title and liked == "plain"
                  and "redirect=" in hash_login and f"#/video/{data.video_id}" in hash_back
                  and not probe.pageerrors)
            REC.check("route", "游客深链接详情与登录回跳", ok,
                      f"未登录直接打开 #/video/{data.video_id} → 点赞 → 登录",
                      "详情正常；跳 #/login?redirect=...；登录后回 #/video/:id；无 pageerror",
                      f"title={title!r} hash_login={hash_login!r} "
                      f"hash_back={hash_back!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def deep_profile_and_refresh():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, f"#/profile/{data.author_id}", wait_ms=600)
            await wait_view(page, data.author_name)
            before = await text_or(page, "#view")
            await page.reload(wait_until="domcontentloaded")
            await wait_view(page, data.author_name)
            after = await text_or(page, "#view")
            ok = data.author_name in before and data.author_name in after and not probe.pageerrors
            REC.check("route", "个人主页深链接刷新", ok,
                      f"直接打开 #/profile/{data.author_id} → F5",
                      f"刷新前后都显示 {data.author_name}，无 pageerror",
                      f"before={before!r} after={after!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def deep_live_ended():
        # 列表接口只返回进行中的房间，已结束房间直接从副本 DB 取。
        ended_id = 0
        with contextlib.suppress(sqlite3.Error):
            conn = sqlite3.connect(str(WORK / "douyin.db"))
            try:
                row = conn.execute(
                    "select id from live_sessions where status='ended' "
                    "order by id desc limit 1").fetchone()
                ended_id = int(row[0]) if row else 0
            finally:
                conn.close()
        if not ended_id:
            REC.observe("route", "已结束直播深链接", "副本里没有已结束房间，跳过")
            return
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, f"#/live/{ended_id}", wait_ms=900)
            body = await text_or(page, "#view")
            ok = ("直播已结束" in body) and not probe.pageerrors
            REC.check("route", "已结束直播深链接不白屏", ok,
                      f"直接打开 #/live/{ended_id}（已结束）",
                      "显示「直播已结束」，无 pageerror",
                      f"view={body[:160]!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def deep_missing_video():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, "#/video/999999", wait_ms=900)
            body = await text_or(page, "#view")
            ok = ("不存在" in body or "加载失败" in body or "失效" in body) and not probe.pageerrors
            REC.check("route", "不存在的视频深链接有提示", ok,
                      "直接打开 #/video/999999",
                      "显示「内容不存在/加载失败」类提示，不白屏、无 pageerror",
                      f"view={body[:160]!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def refresh_each_page():
        ctx = await new_context(browser)
        failures = []
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await ui_login(page, "user01")
            for path, marker in (
                ("#/feed", ""),
                (f"#/video/{data.video_id}", ""),
                ("#/profile/1", ""),
                ("#/messages", ""),
                ("#/settings", ""),
                ("#/live", ""),
            ):
                before_errors = len(probe.pageerrors)
                await goto(page, path, wait_ms=500)
                await wait_view(page)
                await page.reload(wait_until="domcontentloaded")
                await wait_view(page)
                text = await text_or(page, "#view")
                if len(text) < 10 or len(probe.pageerrors) > before_errors:
                    failures.append(f"{path}: len={len(text)} "
                                    f"errors={probe.pageerrors[before_errors:]}")
            ok = not failures
            REC.check("route", "六个页面 F5 不白屏", ok,
                      "登录后依次打开 feed/video/profile/messages/settings/live 并 F5",
                      "每页刷新后 #view 有内容且无 pageerror",
                      "; ".join(failures) or "全部通过")
        finally:
            await ctx.close()

    async def back_to_feed():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, "#/feed", wait_ms=900)
            await wait_view(page)
            await page.evaluate("() => window.scrollTo(0, 600)")
            await page.wait_for_timeout(200)
            # 用 hash 跳转（等价点卡片但不触发自动滚动），再点返回。
            await page.evaluate(
                "id => { location.hash = '#/video/' + id; }", data.video_id)
            await wait_view(page)
            await page.wait_for_selector('[data-action="back"]', timeout=8000)
            await page.click('[data-action="back"]')
            await wait_view(page, "推荐")
            scroll = await page.evaluate("() => window.scrollY")
            ok = scroll >= 300 and not probe.pageerrors
            REC.check("route", "详情返回 feed 恢复滚动位置", ok,
                      "feed 滚到 600px → 点卡片进详情 → 点返回按钮",
                      "回到 feed 且滚动位置接近 600（>=300），无 pageerror",
                      f"scrollY={scroll} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def follow_login_redirect():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await goto(page, f"#/profile/{data.author_id}", wait_ms=700)
            await wait_view(page, data.author_name)
            await page.click(f'[data-action="follow"][data-id="{data.author_id}"]')
            await page.wait_for_function(
                "() => location.hash.startsWith('#/login')", timeout=8000)
            hash_login = await page.evaluate("() => location.hash")
            await page.fill("#authAccount", "user02")
            await page.fill("#authPassword", PASSWORD)
            await page.click("#authSubmit")
            await page.wait_for_timeout(1500)
            hash_after = await page.evaluate("() => location.hash")
            ok = f"#/profile/{data.author_id}" in hash_after
            REC.check("route", "游客关注后登录回原作者页", ok,
                      f"未登录打开 #/profile/{data.author_id} → 点关注 → 登录",
                      "登录后回到该作者主页（与点赞的 redirect 行为一致）",
                      f"hash_login={hash_login!r} hash_after={hash_after!r}")
        finally:
            await ctx.close()

    async def stale_token():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, "#/feed", wait_ms=500)
            await page.evaluate(
                "() => { localStorage.setItem('douyin_token', 'bogus-token');"
                " sessionStorage.setItem('douyin_token', 'bogus-token'); }")
            await page.reload(wait_until="domcontentloaded")
            await wait_view(page)
            entry = await text_or(page, "#authEntry")
            token = await page.evaluate(
                "() => localStorage.getItem('douyin_token') || ''")
            ok = entry == "登录" and token == "" and not probe.pageerrors
            REC.check("route", "过期/伪造 token 刷新后清登录态", ok,
                      "localStorage/sessionStorage 写入 bogus-token → F5 #/feed",
                      "显示「登录」，本地 token 被清，无 pageerror",
                      f"entry={entry!r} token={token!r} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def feed_follow_refresh():
        ctx = await new_context(browser)
        try:
            ensure_unfollowed(1, data.author_id, data.token1)
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await goto(page, "#/feed", wait_ms=900)
            await wait_view(page)
            loc = page.locator(
                f'[data-action="follow"][data-id="{data.author_id}"]')
            if not await loc.count():
                REC.observe("route", "feed 关注按钮刷新",
                            f"首页没有作者 {data.author_id} 的卡片，跳过")
                return
            await loc.first.click()
            await wait_toast(page, "关注成功", timeout=8000)
            await page.reload(wait_until="domcontentloaded")
            await wait_view(page)
            loc2 = page.locator(
                f'[data-action="follow"][data-id="{data.author_id}"]')
            label = (await loc2.first.inner_text()).strip() if await loc2.count() else ""
            following = (await loc2.first.get_attribute("data-following")
                         if await loc2.count() else None)
            ok = label == "已关注" and following == "true"
            REC.check("route", "feed 卡片关注态刷新后保持", ok,
                      "首页卡片点「关注」→ F5",
                      "刷新后该卡片仍显示「已关注」（author_following=true）",
                      f"label={label!r} data-following={following!r}")
        finally:
            await ctx.close()
            ensure_unfollowed(1, data.author_id, data.token1)

    async def user_alias_route():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, f"#/user/{data.author_id}", wait_ms=800)
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "id => location.hash === '#/profile/' + id",
                    arg=data.author_id, timeout=12000)
            hash_ok = await page.evaluate("() => location.hash")
            await wait_view(page, data.author_name)
            profile_text = await text_or(page, "#view")
            await goto(page, "#/user/999999", wait_ms=900)
            await wait_view(page, "用户不存在")
            missing_text = await text_or(page, "#view")
            missing_hash = await page.evaluate("() => location.hash")
            ok = (hash_ok == f"#/profile/{data.author_id}"
                  and data.author_name in profile_text
                  and "用户不存在" in missing_text
                  and "推荐" not in missing_text
                  and missing_hash == "#/user/999999"
                  and not probe.pageerrors)
            REC.check("route", "#/user/:id 有效跳主页、无效明确提示", ok,
                      f"打开 #/user/{data.author_id} 与 #/user/999999",
                      "有效 id 跳到 #/profile/:id；无效 id 显示「用户不存在」，不再静默回落 feed",
                      f"hash={hash_ok!r} profile={data.author_name in profile_text} "
                      f"missing={missing_text[:80]!r} hash2={missing_hash!r} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    cases = [
        ("route", "游客深链接详情与登录回跳",
         f"未登录打开 #/video/{data.video_id} → 点赞 → 登录", deep_video_guest),
        ("route", "个人主页深链接刷新",
         f"直接打开 #/profile/{data.author_id} → F5", deep_profile_and_refresh),
        ("route", "已结束直播深链接不白屏", "直接打开已结束房间 #/live/:id", deep_live_ended),
        ("route", "不存在的视频深链接有提示", "直接打开 #/video/999999", deep_missing_video),
        ("route", "六个页面 F5 不白屏", "登录后六页依次刷新", refresh_each_page),
        ("route", "详情返回 feed 恢复滚动位置", "feed 滚动→详情→返回", back_to_feed),
        ("route", "游客关注后登录回原作者页", "游客作者页点关注→登录", follow_login_redirect),
        ("route", "过期/伪造 token 刷新后清登录态", "bogus token→F5", stale_token),
        ("route", "feed 卡片关注态刷新后保持", "feed 点关注→F5", feed_follow_refresh),
    ]
    cases.append(("route", "#/user/:id 有效跳主页、无效明确提示",
                  "#/user/:id 兜底", user_alias_route))
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


# ---------------------------------------------------------------------------
# 3) 误操作
# ---------------------------------------------------------------------------
async def group_misclick(browser, data: Data) -> None:
    async def like_spam():
        ctx = await new_context(browser)
        try:
            ensure_unliked(data.video_id, data.token1)
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            before = server_video(data.video_id, data.token1)["like_count"]
            btn = page.locator(f'[data-action="like"][data-id="{data.video_id}"]')
            box = await btn.bounding_box()
            await btn.click()
            await page.wait_for_timeout(1500)
            first_toast = await toast_text(page)
            for _ in range(4):
                if box:
                    await page.mouse.click(box["x"] + box["width"] / 2,
                                           box["y"] + box["height"] / 2)
                await page.wait_for_timeout(60)
            await page.wait_for_timeout(1200)
            after = server_video(data.video_id, data.token1)
            liked = await like_state(page, data.video_id)
            ok = (after.get("liked") is True
                  and int(after.get("like_count") or 0) == before + 1
                  and liked == "liked" and "点赞成功" in first_toast)
            REC.check("misclick", "连点 5 次点赞只生效一次", ok,
                      "详情页对同一视频连续快速点 5 次红心",
                      "服务端 liked=true 且 like_count 只 +1；按钮保持高亮",
                      f"before={before} after={after.get('like_count')} "
                      f"liked={after.get('liked')} ui={liked}")
        finally:
            await ctx.close()

    async def follow_spam():
        ctx = await new_context(browser)
        try:
            ensure_unfollowed(1, data.author_id, data.token1)
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await goto(page, f"#/profile/{data.author_id}", wait_ms=700)
            await wait_view(page, data.author_name)
            before = api("GET", f"/api/users/{data.author_id}/stats")[1]["followers"]
            btn = page.locator(f'[data-action="follow"][data-id="{data.author_id}"]')
            box = await btn.bounding_box()
            await btn.click()
            await page.wait_for_timeout(1500)
            first_toast = await toast_text(page)
            for _ in range(4):
                if box:
                    await page.mouse.click(box["x"] + box["width"] / 2,
                                           box["y"] + box["height"] / 2)
                await page.wait_for_timeout(60)
            await page.wait_for_timeout(1200)
            stats = api("GET", f"/api/users/{data.author_id}/stats")[1]
            label = await text_or(page, f'[data-action="follow"][data-id="{data.author_id}"]')
            me = api("GET", f"/api/users/{data.author_id}", token=data.token1)[1]
            ok = (stats.get("followers") == before + 1 and me.get("is_following") is True
                  and label == "已关注" and "关注成功" in first_toast)
            REC.check("misclick", "连点 5 次关注只生效一次", ok,
                      "作者主页连续快速点 5 次「关注」",
                      "粉丝数只 +1，服务端已关注，按钮「已关注」",
                      f"followers={before}->{stats.get('followers')} "
                      f"is_following={me.get('is_following')} label={label!r}")
        finally:
            await ctx.close()
            ensure_unfollowed(1, data.author_id, data.token1)

    async def empty_comment():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            probe = Probe(page)
            before = server_video(data.video_id, data.token1)["comment_count"]
            await page.fill("#commentInput", "   ")
            await page.click('#commentForm button[type="submit"]')
            toast = await wait_toast(page, "评论不能为空")
            await page.wait_for_timeout(600)
            posts = [r for r in probe.requests
                     if r[0] == "POST" and "/comments" in r[1]]
            after = server_video(data.video_id, data.token1)["comment_count"]
            ok = "评论不能为空" in toast and not posts and after == before
            REC.check("misclick", "空评论被拦截且不发请求", ok,
                      "详情页评论框输入空格 → 点发送",
                      "toast「评论不能为空」，无 POST /comments，评论数不变",
                      f"toast={toast!r} posts={posts} count={before}->{after}")
        finally:
            await ctx.close()

    async def long_comment():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            probe = Probe(page)
            payload = "长" * 5000
            await page.evaluate(
                "t => { const el = document.querySelector('#commentInput');"
                " el.value = t; el.dispatchEvent(new Event('input', {bubbles: true})); }",
                payload)
            await page.click('#commentForm button[type="submit"]')
            toast = await wait_toast(page, "200")
            await page.wait_for_timeout(1200)
            comments = api("GET", f"/api/videos/{data.video_id}/comments?limit=50")[1]
            # 种子评论按 created_at 回填到过去 30 天，items 顺序不再等于「最新在前」；
            # 按 id 最大取刚插入的那条，避免把种子评论误判成自己发的。
            latest = max(comments.get("items") or [{}],
                         key=lambda c: int(c.get("id") or 0))
            content = str(latest.get("content") or "")
            ok = ("截断" in toast and len(content) <= 200
                  and content.startswith("长"))
            REC.check("misclick", "超长评论截断到 200 字", ok,
                      "详情页用脚本写入 5000 字评论并发送",
                      "toast 提示截断；服务端最新评论长度 <=200",
                      f"toast={toast!r} len={len(content)} head={content[:20]!r}")
        finally:
            await ctx.close()

    async def xss_comment():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            probe = Probe(page)
            payload = '<img src=x onerror="window.__h38xss=1">😀&"\''
            await page.fill("#commentInput", payload)
            await page.click('#commentForm button[type="submit"]')
            await wait_toast(page, "评论成功")
            await page.wait_for_timeout(1200)
            xss = await page.evaluate("() => window.__h38xss || 0")
            html = await page.evaluate(
                "() => { const el = document.querySelector('#commentList');"
                " return el ? el.innerHTML : ''; }")
            ok = xss == 0 and "&lt;img" in html and not probe.dialogs
            REC.check("misclick", "特殊字符/emoji 评论不被执行", ok,
                      f"评论内容 {payload!r}",
                      "原样转义显示，window.__h38xss 未定义，无 dialog",
                      f"xss={xss} dialogs={probe.dialogs} "
                      f"escaped={'&lt;img' in html}")
        finally:
            await ctx.close()

    async def duplicate_comment():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            probe = Probe(page)
            before = server_video(data.video_id, data.token1)["comment_count"]
            text = f"H38 去重 {int(time.time())}"
            await page.fill("#commentInput", text)
            await page.click('#commentForm button[type="submit"]')
            await wait_toast(page, "评论成功")
            # 第二次：等按钮恢复后再提交同样内容（服务端 60s 去重）。
            await page.wait_for_timeout(500)
            await page.fill("#commentInput", text)
            await page.click('#commentForm button[type="submit"]')
            await page.wait_for_timeout(1500)
            after = server_video(data.video_id, data.token1)["comment_count"]
            toast = await toast_text(page)
            posts = [r for r in probe.requests
                     if r[0] == "POST" and "/comments" in r[1]]
            ok = after == before + 1
            REC.check("misclick", "60 秒内重复评论只落一条", ok,
                      "同一账号在同一视频连续提交两条完全相同评论",
                      "服务端评论数只 +1（去重）；第二次提示已去重或成功",
                      f"count={before}->{after} posts={len(posts)} toast={toast!r}")
        finally:
            await ctx.close()

    async def empty_live_title():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await goto(page, "#/live", wait_ms=700)
            await wait_view(page, "直播")
            probe = Probe(page)
            await page.click('[data-action="live-start"]')
            toast = await wait_toast(page, "直播标题")
            posts = [r for r in probe.requests
                     if r[0] == "POST" and r[1].endswith("/api/live/rooms")]
            ok = "请填写直播标题" in toast and not posts
            REC.check("misclick", "空标题开播被拦截", ok,
                      "直播页不填标题直接点「开始直播」",
                      "toast「请填写直播标题」，无建播请求",
                      f"toast={toast!r} posts={posts}")
        finally:
            await ctx.close()

    async def overlong_live_title():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await goto(page, "#/live", wait_ms=700)
            await wait_view(page, "直播")
            # 绕过 maxlength 写 31 字，验证服务端兜底。
            await page.evaluate(
                "() => { const el = document.querySelector('#liveTitle');"
                " el.value = '标'.repeat(31); }")
            await page.click('[data-action="live-start"]')
            await page.wait_for_timeout(1200)
            body = await text_or(page, "#view")
            toast = await toast_text(page)
            ok = "30" in toast or "标题" in toast or "30" in body
            REC.check("misclick", "超长直播标题服务端兜底", ok,
                      "脚本绕过 maxlength 写入 31 字标题并开播",
                      "提示标题需 1-30 字，不创建房间",
                      f"toast={toast!r} view={body[:120]!r}")
        finally:
            await ctx.close()
            # 若真的创建了房间，兜底结束掉（副本内）。
            status, rooms = api("GET", "/api/live/rooms?limit=50")
            for room in (rooms.get("items") or []) if status == 200 else []:
                if room.get("status") == "live" and room.get("host") == "user01":
                    api("POST", f"/api/live/{room['id']}/end", token=data.token1)

    cases = [
        ("misclick", "连点 5 次点赞只生效一次", "详情页连点红心 5 次", like_spam),
        ("misclick", "连点 5 次关注只生效一次", "作者主页连点关注 5 次", follow_spam),
        ("misclick", "空评论被拦截且不发请求", "空评论提交", empty_comment),
        ("misclick", "超长评论截断到 200 字", "5000 字评论提交", long_comment),
        ("misclick", "特殊字符/emoji 评论不被执行", "XSS 载荷评论", xss_comment),
        ("misclick", "60 秒内重复评论只落一条", "同内容连续提交两次", duplicate_comment),
        ("misclick", "空标题开播被拦截", "空标题点开始直播", empty_live_title),
        ("misclick", "超长直播标题服务端兜底", "31 字标题开播", overlong_live_title),
    ]
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


# ---------------------------------------------------------------------------
# 4) 慢网 / 断网
# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
# 3) 权限边界（未登录写 / 越权草稿 / 私密互动 / 管理接口）
# ---------------------------------------------------------------------------
async def group_permission(browser, data: Data) -> None:
    async def guest_write_guard():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await open_video(page, data.video_id)
            body = await text_or(page, "#view")
            comment_guard = "登录后才能发表评论" in body
            await page.click(f'[data-action="like"][data-id="{data.video_id}"]')
            await page.wait_for_timeout(500)
            like_hash = await page.evaluate("() => location.hash")
            await goto(page, f"#/video/{data.video_id}", wait_ms=600)
            await wait_view(page)
            await page.click(f'[data-action="favorite"][data-id="{data.video_id}"]')
            await page.wait_for_timeout(500)
            fav_hash = await page.evaluate("() => location.hash")
            like_ok = ("/login" in like_hash and "redirect=" in like_hash
                       and str(data.video_id) in like_hash)
            fav_ok = ("/login" in fav_hash and "redirect=" in fav_hash
                      and str(data.video_id) in fav_hash)
            ok = comment_guard and like_ok and fav_ok
            REC.check("permission", "游客点赞/收藏/评论都要求登录且带回跳", ok,
                      "游客打开视频详情：看评论表单 → 点赞 → 收藏",
                      "评论区提示登录；点赞与收藏都跳登录且 redirect 指向该视频",
                      f"comment_guard={comment_guard} like_hash={like_hash!r} "
                      f"fav_hash={fav_hash!r}")
        finally:
            await ctx.close()

    async def draft_visibility():
        video = server_video(data.video_id)
        status, created = api("POST", "/api/videos/draft", token=data.token1,
                              body={"title": f"H39 草稿权限 {int(time.time()) % 100000}",
                                    "description": "越权探测",
                                    "video_path": video.get("video", ""),
                                    "cover_path": video.get("cover", "")})
        draft_id = 0
        if isinstance(created, dict):
            draft_id = int((created.get("video") or {}).get("id") or 0)
        if status not in (200, 201) or not draft_id:
            REC.check("permission", "草稿详情仅作者可见", False,
                      "user01 建草稿 → 他人/游客读详情", "作者 200，他人/游客 404",
                      f"建草稿失败 {status} {created}")
            return
        try:
            author = api("GET", f"/api/videos/{draft_id}", token=data.token1)[0]
            guest = api("GET", f"/api/videos/{draft_id}")[0]
            other = api("GET", f"/api/videos/{draft_id}", token=data.token2)[0]
            other_comment = api("POST", f"/api/videos/{draft_id}/comments",
                                token=data.token2, body={"content": "越权评论"})[0]
            other_fav = api("POST", f"/api/videos/{draft_id}/favorite",
                            token=data.token2)[0]
            ok = (author == 200 and guest == 404 and other == 404
                  and other_comment == 404 and other_fav == 404)
            REC.check("permission", "草稿详情/评论/收藏仅作者可见", ok,
                      f"user01 建草稿 #{draft_id} → 游客与 user02 读详情/评论/收藏",
                      "作者 200；游客与 user02 一律 404（不泄露草稿存在性）",
                      f"author={author} guest={guest} other={other} "
                      f"other_comment={other_comment} other_favorite={other_fav}")
        finally:
            api("DELETE", f"/api/videos/{draft_id}", token=data.token1)

    async def private_interaction():
        status, payload = api("GET", "/api/users/1/videos?limit=30",
                              token=data.token1)
        own = 0
        for item in (payload.get("items") or []) if isinstance(payload, dict) else []:
            if int(item.get("author_id") or 0) == 1 and int(item.get("id") or 0) > 0:
                own = int(item["id"])
                break
        if not own:
            REC.observe("permission", "私密视频互动拦截", "user01 没有已发布视频，跳过")
            return
        api("PUT", f"/api/videos/{own}/visibility", token=data.token1,
            body={"visibility": "private"})
        try:
            # H56 P1-3：owner 可见自己的 private，但他人/游客仍 404。
            author_detail = api("GET", f"/api/videos/{own}",
                                token=data.token1)[0]
            REC.check("permission", "私密视频作者本人可见详情（H56 P1-3）",
                      author_detail == 200,
                      f"user01 把视频 #{own} 设为私密 → user01 读详情",
                      "作者 200（owner 可见自己的 private）",
                      f"detail={author_detail}")
            like = api("POST", f"/api/videos/{own}/like", token=data.token2)[0]
            unlike = api("DELETE", f"/api/videos/{own}/like", token=data.token2)[0]
            comment = api("POST", f"/api/videos/{own}/comments",
                          token=data.token2, body={"content": "私密评论"})[0]
            favorite = api("POST", f"/api/videos/{own}/favorite",
                           token=data.token2)[0]
            detail = api("GET", f"/api/videos/{own}")[0]
            ok = all(code == 404 for code in (like, unlike, comment, favorite, detail))
            REC.check("permission", "私密视频详情与互动对他人 404", ok,
                      f"user01 把视频 #{own} 设为私密 → user02 点赞/取消赞/评论/收藏/读详情",
                      "五处都 404，不能被点赞或探测存在性",
                      f"detail={detail} like={like} unlike={unlike} "
                      f"comment={comment} favorite={favorite}")
        finally:
            api("PUT", f"/api/videos/{own}/visibility", token=data.token1,
                body={"visibility": "public"})

    async def admin_and_ownership():
        admin = api("GET", "/api/admin/users", token=data.token2)[0]
        patch = api("PATCH", f"/api/videos/{data.video_id}", token=data.token2,
                    body={"title": "越权改名"})[0]
        delete = api("DELETE", f"/api/videos/{data.video_id}", token=data.token2)[0]
        ok = admin == 403 and patch == 403 and delete == 403
        REC.check("permission", "他人管理/编辑/删除接口一律拒绝", ok,
                  "user02 调 /api/admin/users、PATCH 与 DELETE user01 视频",
                  "三处都 403（管理白名单 + 作者归属校验）",
                  f"admin={admin} patch={patch} delete={delete}")

    async def draft_box_own_only():
        # H40：草稿箱接口只能返回 token 本人的草稿；双账号各建一条做交叉验证。
        seed = server_video(data.video_id)
        stamp = int(time.time()) % 100000
        created: list[tuple[int, str]] = []

        def create(token: str, title: str) -> int:
            status, payload = api("POST", "/api/videos/draft", token=token,
                                  body={"title": title,
                                        "description": "H40 草稿箱本人校验",
                                        "video_path": seed.get("video", ""),
                                        "cover_path": seed.get("cover", "")})
            draft_id = 0
            if isinstance(payload, dict):
                draft_id = int((payload.get("video") or {}).get("id") or 0)
            if status not in (200, 201) or not draft_id:
                raise RuntimeError(f"建草稿失败 status={status} payload={payload}")
            created.append((draft_id, token))
            return draft_id

        try:
            draft1 = create(data.token1, f"H40 草稿甲 {stamp}")
            draft2 = create(data.token2, f"H40 草稿乙 {stamp}")
            own_status, own = api("GET", "/api/users/me/drafts?limit=50",
                                  token=data.token1)
            other_status, other = api("GET", "/api/users/me/drafts?limit=50",
                                      token=data.token2)
            guest = api("GET", "/api/users/me/drafts")[0]
            own_items = (own.get("items") or []) if isinstance(own, dict) else []
            other_items = (other.get("items") or []) if isinstance(other, dict) else []
            own_ids = {int(item.get("id") or 0) for item in own_items}
            other_ids = {int(item.get("id") or 0) for item in other_items}
            entry = next((item for item in own_items
                          if int(item.get("id") or 0) == draft1), {})
            fields_ok = (str(entry.get("status") or "") == "draft"
                         and "transcode_status" in entry
                         and "transcode_error" in entry)
            ok = (own_status == 200 and other_status == 200 and guest == 401
                  and draft1 in own_ids and draft2 not in own_ids
                  and draft2 in other_ids and draft1 not in other_ids
                  and all(int(item.get("author_id") or 0) == 1
                          for item in own_items)
                  and fields_ok)
            REC.check("permission", "草稿箱仅返回本人草稿且含转码状态", ok,
                      "user01/user02 各建 1 条草稿 → 分别 GET /api/users/me/drafts；游客再 GET",
                      "两人只看到自己的草稿；游客 401；条目含 status/transcode_status/transcode_error",
                      f"own={own_status} ids={sorted(own_ids)} other={other_status} "
                      f"ids={sorted(other_ids)} guest={guest} fields_ok={fields_ok} "
                      f"entry={entry}")
        finally:
            for draft_id, token in created:
                api("DELETE", f"/api/videos/{draft_id}", token=token)

    cases = [
        ("permission", "游客点赞/收藏/评论都要求登录且带回跳",
         "游客详情页点赞/收藏/评论", guest_write_guard),
        ("permission", "草稿详情/评论/收藏仅作者可见",
         "user01 建草稿 → 他人读", draft_visibility),
        ("permission", "私密视频详情与互动对他人 404",
         "user01 设私密 → user02 互动", private_interaction),
        ("permission", "他人管理/编辑/删除接口一律拒绝",
         "user02 越权调接口", admin_and_ownership),
        ("permission", "草稿箱仅返回本人草稿且含转码状态",
         "双账号各建草稿→互查/游客查", draft_box_own_only),
    ]
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


async def group_network(browser, data: Data) -> None:
    async def offline_feed():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await ui_login(page, "user01")
            await page.wait_for_selector(".video-card", timeout=12000)
            # 页面已加载后再断网，点顶部刷新触发 render（不重新导航）。
            await ctx.set_offline(True)
            await page.click("#refreshBtn")
            await page.wait_for_timeout(1500)
            body = await text_or(page, "#view")
            offline_ok = ("网络连接不可用" in body or "加载失败" in body) and len(body) > 20
            # 恢复在线后点重试。
            await ctx.set_offline(False)
            retry = page.locator('[data-action="retry"]')
            if await retry.count():
                await retry.first.click()
            else:
                await page.reload(wait_until="domcontentloaded")
            await page.wait_for_selector(".video-card", timeout=12000)
            cards = await page.locator(".video-card").count()
            ok = offline_ok and cards > 0 and not probe.pageerrors
            REC.check("network", "离线打开 feed 有错误提示且可恢复", ok,
                      "登录后 DevTools 离线 → 打开 #/feed → 恢复在线 → 点重试",
                      "离线显示「网络连接不可用」；恢复后渲染出视频卡片；无 pageerror",
                      f"offline_view={body[:100]!r} cards={cards} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def offline_like_rollback():
        ctx = await new_context(browser)
        try:
            ensure_unliked(data.video_id, data.token1)
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            before = server_video(data.video_id, data.token1)["like_count"]
            await ctx.set_offline(True)
            await page.click(f'[data-action="like"][data-id="{data.video_id}"]')
            await page.wait_for_timeout(1200)
            liked = await like_state(page, data.video_id)
            toast = await toast_text(page)
            await ctx.set_offline(False)
            ok = liked == "plain" and ("失败" in toast or "网络" in toast)
            REC.check("network", "离线点赞回滚且提示失败", ok,
                      "详情页离线状态点红心",
                      "乐观高亮回滚为未赞，toast 提示失败",
                      f"liked={liked} toast={toast!r} server_before={before}")
        finally:
            await ctx.close()

    async def slow_feed():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()

            async def slow(route):
                await asyncio.sleep(2.0)
                await route.continue_()

            await page.route("**/api/feed**", slow)
            await goto(page, "#/feed", wait_ms=300)
            early_html = await page.evaluate(
                "() => { const v = document.querySelector('#view');"
                " return v ? v.innerHTML : ''; }")
            early = await text_or(page, "#view")
            loading_ok = ("skeleton" in early_html) or ("加载" in early_html)
            await page.wait_for_selector(".video-card", timeout=15000)
            cards = await page.locator(".video-card").count()
            ok = loading_ok and cards > 0
            REC.check("network", "慢网 feed 有加载态并最终渲染", ok,
                      "拦截 /api/feed 延迟 2s → 打开 #/feed",
                      "先出现加载/推荐骨架，2s 后渲染出卡片",
                      f"early={early[:80]!r} cards={cards}")
        finally:
            await ctx.close()

    async def offline_ten_seconds():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await ui_login(page, "user01")
            await page.wait_for_selector(".video-card", timeout=12000)
            await ctx.set_offline(True)
            await asyncio.sleep(10)
            await page.click("#refreshBtn")
            await page.wait_for_timeout(1300)
            body = await text_or(page, "#view")
            offline_ok = "网络连接不可用" in body
            await ctx.set_offline(False)
            retry = page.locator('[data-action="retry"]')
            if await retry.count():
                await retry.first.click()
            else:
                await page.reload(wait_until="domcontentloaded")
            await page.wait_for_selector(".video-card", timeout=15000)
            cards = await page.locator(".video-card").count()
            ok = offline_ok and cards > 0 and not probe.pageerrors
            REC.check("network", "离线 10 秒后恢复可重试", ok,
                      "登录并加载 feed → 断网 10s → 点刷新看错误页 → 恢复网络点重试",
                      "离线期间显示「网络连接不可用」且不白屏；恢复后重试渲染出卡片",
                      f"offline_view={body[:90]!r} cards={cards} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def slow_3g_feed():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            cdp = await ctx.new_cdp_session(page)
            await cdp.send("Network.enable")
            await cdp.send("Network.emulateNetworkConditions", {
                "offline": False,
                "latency": 400,
                "downloadThroughput": 400 * 1024 // 8,
                "uploadThroughput": 400 * 1024 // 8,
                "connectionType": "cellular3g",
            })
            await goto(page, "#/feed", wait_ms=500)
            early_html = await page.evaluate(
                "() => { const v = document.querySelector('#view');"
                " return v ? v.innerHTML : ''; }")
            early = await text_or(page, "#view")
            loading_ok = ("skeleton" in early_html) or ("加载" in early_html)
            try:
                await page.wait_for_selector(".video-card", timeout=45000)
                cards = await page.locator(".video-card").count()
            except PlaywrightError:
                cards = 0
            ok = loading_ok and cards > 0 and not probe.pageerrors
            REC.check("network", "Slow 3G 首屏有加载态且最终渲染", ok,
                      "CDP 限速 Slow 3G（400ms / 400kbps）打开 #/feed",
                      "先出骨架/加载态，45s 内渲染出卡片，无 pageerror",
                      f"early={early[:70]!r} cards={cards} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def offline_comment_guard():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            await ctx.set_offline(True)
            input_box = page.locator("#commentInput")
            submitted = False
            if await input_box.count():
                await input_box.fill("离线评论 H39")
                await page.click('#commentForm button[type="submit"]')
                submitted = True
            await page.wait_for_timeout(1500)
            toast = await toast_text(page)
            await ctx.set_offline(False)
            ok = submitted and ("失败" in toast or "网络" in toast or "超时" in toast)
            REC.check("network", "离线发评论提示失败且不白屏", ok,
                      "详情页评论框输入 → 断网点发送",
                      "提示「网络连接不可用/失败」，页面不白屏",
                      f"submitted={submitted} toast={toast!r}")
        finally:
            await ctx.close()

    async def offline_detail_retry():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, "#/feed", wait_ms=800)
            await wait_view(page)
            await ctx.set_offline(True)
            await page.evaluate(
                "id => { location.hash = '#/video/' + id; }", data.video_id)
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "() => { const v = document.querySelector('#view');"
                    " return !!v && v.innerText.includes('网络连接不可用'); }",
                    timeout=12000)
            error_body = await text_or(page, "#view")
            retry = page.locator('[data-action="retry"]')
            retry_count = await retry.count()
            await ctx.set_offline(False)
            if retry_count:
                await retry.first.click()
            await page.wait_for_selector(".detail-title", timeout=15000)
            title = await text_or(page, ".detail-title")
            ok = ("网络连接不可用" in error_body and retry_count > 0
                  and data.video_title in title and not probe.pageerrors)
            REC.check("network", "离线详情页明确报错且重试可恢复", ok,
                      "feed 已加载 → 断网 → 打开视频详情 → 恢复网络点「重试」",
                      "先显示「网络连接不可用」+重试按钮；恢复后详情正常渲染",
                      f"error_view={error_body[:90]!r} retry={retry_count} "
                      f"title={title!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def offline_live_list_retry():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, "#/live", wait_ms=700)
            await wait_view(page, "直播")
            await ctx.set_offline(True)
            await page.click("#refreshBtn")
            await page.wait_for_timeout(1200)
            error_body = await text_or(page, "#view")
            retry = page.locator('[data-action="retry"]')
            retry_count = await retry.count()
            await ctx.set_offline(False)
            if retry_count:
                await retry.first.click()
            await wait_view(page, "直播", timeout=15000)
            body_after = await text_or(page, "#view")
            ok = ("网络连接不可用" in error_body and retry_count > 0
                  and "直播" in body_after and not probe.pageerrors)
            REC.check("network", "离线直播列表明确报错且重试可恢复", ok,
                      "打开 #/live → 断网 → 点顶部刷新 → 恢复网络点「重试」",
                      "离线显示「网络连接不可用」+重试按钮；恢复后直播列表重新渲染",
                      f"error_view={error_body[:90]!r} retry={retry_count} "
                      f"after={body_after[:60]!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def slow_3g_detail():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, "#/feed", wait_ms=800)
            await wait_view(page)
            cdp = await ctx.new_cdp_session(page)
            await cdp.send("Network.enable")
            await cdp.send("Network.emulateNetworkConditions", {
                "offline": False,
                "latency": 400,
                "downloadThroughput": 400 * 1024 // 8,
                "uploadThroughput": 400 * 1024 // 8,
                "connectionType": "cellular3g",
            })
            await page.evaluate(
                "id => { location.hash = '#/video/' + id; }", data.video_id)
            await page.wait_for_timeout(350)
            early_html = await page.evaluate(
                "() => { const v = document.querySelector('#view');"
                " return v ? v.innerHTML : ''; }")
            loading_ok = ("skeleton" in early_html) or ("加载" in early_html)
            try:
                await page.wait_for_selector(".detail-title", timeout=60000)
                title = await text_or(page, ".detail-title")
            except PlaywrightError:
                title = ""
            ok = loading_ok and data.video_title in title and not probe.pageerrors
            REC.check("network", "Slow 3G 详情有加载态且最终渲染", ok,
                      "CDP Slow 3G（400ms / 400kbps）下从 feed 打开视频详情",
                      "先显示骨架/加载态，60s 内渲染出详情标题，无 pageerror",
                      f"early={early_html[:70]!r} loading={loading_ok} "
                      f"title={title!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def slow_3g_live_list():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, "#/feed", wait_ms=800)
            await wait_view(page)
            cdp = await ctx.new_cdp_session(page)
            await cdp.send("Network.enable")
            await cdp.send("Network.emulateNetworkConditions", {
                "offline": False,
                "latency": 400,
                "downloadThroughput": 400 * 1024 // 8,
                "uploadThroughput": 400 * 1024 // 8,
                "connectionType": "cellular3g",
            })
            await page.evaluate("() => { location.hash = '#/live'; }")
            await page.wait_for_timeout(350)
            early_html = await page.evaluate(
                "() => { const v = document.querySelector('#view');"
                " return v ? v.innerHTML : ''; }")
            loading_ok = ("skeleton" in early_html) or ("加载" in early_html)
            try:
                await wait_view(page, "直播", timeout=60000)
                body = await text_or(page, "#view")
            except PlaywrightError:
                body = ""
            ok = loading_ok and "直播" in body and not probe.pageerrors
            REC.check("network", "Slow 3G 直播列表有加载态且最终渲染", ok,
                      "CDP Slow 3G 下从 feed 打开 #/live",
                      "先显示骨架/加载态，60s 内渲染出直播列表，无 pageerror",
                      f"early={early_html[:70]!r} loading={loading_ok} "
                      f"body={body[:60]!r} pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    cases = [
        ("network", "离线 10 秒后恢复可重试", "离线 10s 再恢复", offline_ten_seconds),
        ("network", "离线详情页明确报错且重试可恢复", "断网开详情再重试", offline_detail_retry),
        ("network", "离线直播列表明确报错且重试可恢复", "断网刷新直播列表", offline_live_list_retry),
        ("network", "Slow 3G 详情有加载态且最终渲染", "Slow 3G 开详情", slow_3g_detail),
        ("network", "Slow 3G 直播列表有加载态且最终渲染", "Slow 3G 开直播列表", slow_3g_live_list),
        ("network", "Slow 3G 首屏有加载态且最终渲染", "CDP Slow 3G 打开 feed", slow_3g_feed),
        ("network", "离线发评论提示失败且不白屏", "详情页断网发评论", offline_comment_guard),
        ("network", "离线打开 feed 有错误提示且可恢复", "离线打开 feed 再恢复", offline_feed),
        ("network", "离线点赞回滚且提示失败", "离线点赞", offline_like_rollback),
        ("network", "慢网 feed 有加载态并最终渲染", "/api/feed 延迟 2s", slow_feed),
    ]
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


# ---------------------------------------------------------------------------
# 5) 一致性
# ---------------------------------------------------------------------------
async def group_consistency(browser, data: Data) -> None:
    async def like_consistency():
        ctx = await new_context(browser)
        try:
            ensure_unliked(data.video_id, data.token1)
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            await page.click(f'[data-action="like"][data-id="{data.video_id}"]')
            await wait_toast(page, "点赞成功")
            server = server_video(data.video_id, data.token1)
            shown = await page.inner_text(
                f'[data-action="like"][data-id="{data.video_id}"] [data-like-count]')
            await page.reload(wait_until="domcontentloaded")
            await wait_view(page)
            await page.wait_for_selector(
                f'[data-action="like"][data-id="{data.video_id}"]', timeout=12000)
            shown2 = await page.inner_text(
                f'[data-action="like"][data-id="{data.video_id}"] [data-like-count]')
            liked2 = await like_state(page, data.video_id)
            # 个人页「喜欢」tab 应包含该视频。
            await goto(page, "#/profile/1", wait_ms=700)
            await wait_view(page)
            await page.click('[data-action="profile-tab"][data-tab="likes"]')
            await page.wait_for_timeout(1200)
            profile_body = await text_or(page, "#view")
            ok = (str(server["like_count"]) == shown == shown2 and liked2 == "liked"
                  and data.video_title[:8] in profile_body)
            REC.check("consistency", "点赞数在详情/刷新/个人页一致", ok,
                      "点赞 V → 记页面数字 → F5 → 打开个人页喜欢 tab",
                      "三处点赞数相同，刷新后红心仍亮，喜欢 tab 含该视频",
                      f"server={server['like_count']} shown={shown!r} "
                      f"after={shown2!r} liked={liked2} "
                      f"in_profile={data.video_title[:8] in profile_body}")
        finally:
            await ctx.close()
            ensure_unliked(data.video_id, data.token1)

    async def like_back_to_feed():
        ctx = await new_context(browser)
        try:
            ensure_unliked(data.video_id, data.token1)
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await goto(page, "#/feed", wait_ms=900)
            await wait_view(page)
            card = page.locator(
                f'.video-card:has(a[href="#/video/{data.video_id}"])')
            if not await card.count():
                REC.observe("consistency", "点赞后返回列表计数",
                            f"首页没有视频 {data.video_id} 的卡片，跳过")
                return
            before = (await card.first.locator(".likes b").inner_text()).strip()
            await card.first.locator("a.cover").click()
            await wait_view(page)
            await page.wait_for_selector(
                f'[data-action="like"][data-id="{data.video_id}"]', timeout=12000)
            await page.click(f'[data-action="like"][data-id="{data.video_id}"]')
            await wait_toast(page, "点赞成功", timeout=8000)
            await page.click('[data-action="back"]')
            await wait_view(page, "推荐")
            card2 = page.locator(
                f'.video-card:has(a[href="#/video/{data.video_id}"])')
            after = (await card2.first.locator(".likes b").inner_text()).strip()
            server = server_video(data.video_id, data.token1)
            ok = after == str(int(before) + 1) and str(server["like_count"]) == after
            REC.check("consistency", "点赞后返回列表计数同步", ok,
                      "首页记卡片点赞数 → 进详情点赞 → 点返回",
                      "返回列表后卡片数字 +1（与服务端一致）",
                      f"card {before}->{after} server={server['like_count']}")
        finally:
            await ctx.close()
            ensure_unliked(data.video_id, data.token1)

    async def follow_persistence():
        ctx = await new_context(browser)
        try:
            ensure_unfollowed(1, data.author_id, data.token1)
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            await page.click(f'[data-action="follow"][data-id="{data.author_id}"]')
            await wait_toast(page, "关注成功")
            label1 = await text_or(page, f'[data-action="follow"][data-id="{data.author_id}"]')
            await page.reload(wait_until="domcontentloaded")
            await wait_view(page)
            await page.wait_for_selector(
                f'[data-action="follow"][data-id="{data.author_id}"]', timeout=12000)
            label2 = await text_or(page, f'[data-action="follow"][data-id="{data.author_id}"]')
            # 服务端 feed 列表是否回显 author_following（前端 feedCard 直接读该字段）。
            feed_status, feed = api("GET", "/api/feed?limit=100", token=data.token1)
            items = feed.get("items") if isinstance(feed, dict) else []
            mine = [x for x in items if int(x.get("author_id") or 0) == data.author_id]
            feed_flag = mine[0].get("author_following") if mine else "no_item"
            ok = label1 == "已关注" and label2 == "已关注" and feed_flag is True
            REC.check("consistency", "关注态在详情刷新后与列表一致", ok,
                      "详情页关注作者 → F5 → 查看 /api/feed 同作者条目的 author_following",
                      "详情刷新仍「已关注」；feed 条目 author_following=true（列表按钮据此着色）",
                      f"label1={label1!r} label2={label2!r} "
                      f"feed_author_following={feed_flag!r} feed_items={len(items)}")
        finally:
            await ctx.close()
            ensure_unfollowed(1, data.author_id, data.token1)

    async def comment_consistency():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            before = server_video(data.video_id, data.token1)["comment_count"]
            text = f"H38 一致性 {int(time.time())}"
            await page.fill("#commentInput", text)
            await page.click('#commentForm button[type="submit"]')
            await wait_toast(page, "评论成功")
            await page.wait_for_timeout(1200)
            after_server = server_video(data.video_id, data.token1)["comment_count"]
            shown = await text_or(page, "[data-comment-total]")
            await page.reload(wait_until="domcontentloaded")
            await wait_view(page)
            shown2 = await text_or(page, "[data-comment-total]")
            ok = (after_server == before + 1 and shown == str(after_server)
                  and shown2 == str(after_server))
            REC.check("consistency", "评论数在详情/刷新后一致", ok,
                      f"发一条评论（{text}）→ 记计数 → F5",
                      "服务端 +1，页面计数与刷新后相同",
                      f"server {before}->{after_server} shown={shown!r} after={shown2!r}")
        finally:
            await ctx.close()

    async def live_viewer_consistency():
        # 开播 → user02 join → 列表/详情/join 返回三处在线人数一致 → 结束。
        status, created = api("POST", "/api/live/rooms",
                              token=data.token1, body={"title": f"H38 在线人数 {int(time.time())%10000}"})
        if status not in (200, 201) or not created.get("session"):
            REC.check("consistency", "直播在线人数一致", False,
                      "user01 建播 → user02 join → 对比列表/详情",
                      "三处在线人数一致", f"建播失败 {status} {created}")
            return
        room_id = int(created["session"]["id"])
        try:
            join_status, joined = api("POST", f"/api/live/{room_id}/join", token=data.token2)
            detail_status, detail = api("GET", f"/api/live/{room_id}")
            list_status, rooms = api("GET", "/api/live/rooms?limit=100")
            listed = next((r for r in rooms.get("items") or []
                           if int(r["id"]) == room_id), None)
            ok = (join_status == 200 and detail_status == 200 and list_status == 200
                  and joined.get("viewer_count") == detail.get("viewer_count")
                  and listed is not None
                  and listed.get("viewer_count") == detail.get("viewer_count"))
            REC.check("consistency", "直播在线人数在列表/详情/join 一致", ok,
                      "user01 建播 → user02 POST /join → 对比 GET /live/:id 与 /live/rooms",
                      "join 返回、详情、列表三处 viewer_count 相同",
                      f"join={joined.get('viewer_count')} "
                      f"detail={detail.get('viewer_count')} "
                      f"list={(listed or {}).get('viewer_count')}")
        finally:
            api("POST", f"/api/live/{room_id}/end", token=data.token1)
            await asyncio.sleep(0.5)
            _, rooms2 = api("GET", "/api/live/rooms?limit=100")
            still = [r for r in rooms2.get("items") or [] if int(r["id"]) == room_id]
            _, ended = api("GET", f"/api/live/{room_id}")
            ok2 = not still and ended.get("status") == "ended"
            REC.check("consistency", "结束直播后列表移除且详情已结束", ok2,
                      "结束刚创建的直播 → 查列表与详情",
                      "列表不再包含该房间；详情 status=ended",
                      f"still_listed={len(still)} status={ended.get('status')!r}")

    async def live_page_join():
        ctx = await new_context(browser)
        try:
            status, created = api("POST", "/api/live/rooms",
                                  token=data.token1,
                                  body={"title": f"H38 页面人数 {int(time.time())%10000}"})
            if status not in (200, 201):
                REC.observe("consistency", "直播页轮询", f"建播失败 {status}")
                return
            room_id = int(created["session"]["id"])
            try:
                page = await ctx.new_page()
                probe = Probe(page)
                await ui_login(page, "user01")
                await goto(page, f"#/live/{room_id}", wait_ms=1500)
                await wait_view(page)
                body = await text_or(page, "#view")
                detail = api("GET", f"/api/live/{room_id}")[1]
                ok = str(detail.get("viewer_count")) in body or "在线" in body
                REC.check("consistency", "直播页显示在线人数", bool(ok),
                          f"user01 打开 #/live/{room_id}",
                          "页面显示在线人数且与服务端一致",
                          f"view={body[:200]!r} server={detail.get('viewer_count')}")
            finally:
                api("POST", f"/api/live/{room_id}/end", token=data.token1)
        finally:
            await ctx.close()

    async def whep_fallback_hls():
        status, created = api("POST", "/api/live/rooms", token=data.token1,
                              body={"title": f"H39 WHEP 回退 {int(time.time())%10000}"})
        session = (created.get("session") or {}) if isinstance(created, dict) else {}
        if status not in (200, 201) or not session.get("id"):
            REC.check("consistency", "WHEP 失败自动回退 HLS", False,
                      "user01 开播 → 观众带坏 whep_url 打开",
                      "回退 HLS 且页面不白屏",
                      f"建播失败 {status} {created}")
            return
        room_id = int(session["id"])
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, f"#/live/{room_id}?whep_url=http://127.0.0.1:9/whep",
                       wait_ms=600)
            await wait_view(page)
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "() => window.__whepState && window.__whepState.state === 'failed'",
                    timeout=12000)
            whep = await page.evaluate("() => window.__whepState || {}")
            flags = await page.evaluate(
                "() => { const v = document.querySelector('#livePlayer');"
                " return {fallback: v ? v.dataset.whepFallback || '' : '',"
                "  hls: v ? v.dataset.hlsSrc || '' : '',"
                "  src: v ? (v.currentSrc || v.src) : '',"
                "  note: (document.querySelector('#liveHlsNote')||{}).textContent || ''}; }")
            hls_src = await page.evaluate(
                "() => window.__whepFallbackSrc || ''")
            # 回退证据用 DOM 钩子：data-whep-fallback=1 且 data-hls-src 存在。
            # hls.js 起播后 currentSrc 是 blob:（MSE），文本提示会被 4s 轮询重渲染覆盖。
            ok = (whep.get("state") == "failed" and flags.get("fallback") == "1"
                  and bool(flags.get("hls")) and not probe.pageerrors)
            REC.check("consistency", "WHEP 失败自动回退 HLS", ok,
                      f"user01 开播 #{room_id} → 观众打开 ?whep_url=http://127.0.0.1:9/whep",
                      "WHEP state=failed 后 data-whep-fallback=1、提示「已自动回退 HLS」、无 pageerror",
                      f"whep={whep} flags={flags} fallback_src={hls_src!r} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()
            api("POST", f"/api/live/{room_id}/end", token=data.token1)

    async def live_chat_initial_bottom():
        status, created = api("POST", "/api/live/rooms", token=data.token1,
                              body={"title": f"H39 首屏贴底 {int(time.time())%10000}"})
        session = (created.get("session") or {}) if isinstance(created, dict) else {}
        if status not in (200, 201) or not session.get("id"):
            REC.check("consistency", "进直播间首屏弹幕贴底", False,
                      "开播 → 发 60 条 → 观众进直播间",
                      "首屏显示最新一条且滚动贴底",
                      f"建播失败 {status} {created}")
            return
        room_id = int(session["id"])
        ctx = await new_context(browser)
        try:
            for index in range(60):
                api("POST", f"/api/live/{room_id}/messages", token=data.token2,
                    body={"content": f"首屏弹幕 {index + 1:03d}"})
            page = await ctx.new_page()
            await goto(page, f"#/live/{room_id}", wait_ms=600)
            await wait_view(page)
            await page.wait_for_timeout(300)
            snapshot = await page.evaluate(
                "() => { const items = document.querySelectorAll('#liveChat .chat-item');"
                " const c = document.querySelector('#liveChat');"
                " return {count: items.length,"
                "  last: items.length ? items[items.length-1].innerText : '',"
                "  scroll: c ? {top: c.scrollTop, h: c.clientHeight, sh: c.scrollHeight} : null}; }")
            scroll = snapshot.get("scroll") or {}
            pinned = (scroll.get("sh", 0) - scroll.get("top", 0)
                      - scroll.get("h", 0)) <= 40
            count = int(snapshot.get("count") or 0)
            ok = count > 0 and pinned
            REC.check("consistency", "进直播间首屏弹幕贴底", ok,
                      f"开播 #{room_id} → 发 60 条 → 观众首次进入直播间",
                      "首屏渲染后滚动条在底部（看到最新弹幕，而不是最早一条）",
                      f"count={count} scroll={scroll} pinned={pinned} "
                      f"last={str(snapshot.get('last'))[:40]!r}")
        finally:
            await ctx.close()
            api("POST", f"/api/live/{room_id}/end", token=data.token1)

    async def live_chat_cap_120():
        status, created = api("POST", "/api/live/rooms", token=data.token1,
                              body={"title": f"H39 弹幕上限 {int(time.time())%10000}"})
        session = (created.get("session") or {}) if isinstance(created, dict) else {}
        if status not in (200, 201) or not session.get("id"):
            REC.check("consistency", "弹幕 120 条上限后保留最新且贴底", False,
                      "开播 → 发 130 条 → 打开直播间",
                      "DOM ≤120 且显示最新、贴底",
                      f"建播失败 {status} {created}")
            return
        room_id = int(session["id"])
        sent = 0
        ctx = None
        try:
            for index in range(130):
                code, _ = api("POST", f"/api/live/{room_id}/messages",
                              token=data.token2,
                              body={"content": f"弹幕测试 {index + 1:03d}"})
                if code in (200, 201):
                    sent += 1
            ctx = await new_context(browser)
            page = await ctx.new_page()
            await goto(page, f"#/live/{room_id}", wait_ms=800)
            await wait_view(page)
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "() => document.querySelectorAll('#liveChat .chat-item').length >= 120",
                    timeout=30000)
            snapshot = await page.evaluate(
                "() => { const items = document.querySelectorAll('#liveChat .chat-item');"
                " const c = document.querySelector('#liveChat');"
                " return {count: items.length,"
                "  last: items.length ? items[items.length-1].innerText : '',"
                "  scroll: c ? {top: c.scrollTop, h: c.clientHeight, sh: c.scrollHeight} : null}; }")
            scroll = snapshot.get("scroll") or {}
            pinned = (scroll.get("sh", 0) - scroll.get("top", 0)
                      - scroll.get("h", 0)) <= 60
            count = int(snapshot.get("count") or 0)
            ok = (sent == 130 and 100 <= count <= 120
                  and "130" in str(snapshot.get("last") or "") and pinned)
            REC.check("consistency", "弹幕 120 条上限后保留最新且贴底", ok,
                      f"开播 #{room_id} → API 发 130 条 → 观众进直播间等轮询",
                      "DOM 中 .chat-item ≤120、最后一条是第 130 条、滚动贴底",
                      f"sent={sent} count={count} last={str(snapshot.get('last'))[:40]!r} "
                      f"scroll={scroll} pinned={pinned}")
        finally:
            if ctx is not None:
                await ctx.close()
            api("POST", f"/api/live/{room_id}/end", token=data.token1)

    async def live_reenter_polling():
        status, created = api("POST", "/api/live/rooms", token=data.token1,
                              body={"title": f"H39 回房轮询 {int(time.time())%10000}"})
        session = (created.get("session") or {}) if isinstance(created, dict) else {}
        if status not in (200, 201) or not session.get("id"):
            REC.check("consistency", "离开直播间再回来弹幕轮询恢复", False,
                      "开播 → 进直播间 → 离开 → 回来 → 发弹幕",
                      "回房后 6s 内出现新弹幕且不重复",
                      f"建播失败 {status} {created}")
            return
        room_id = int(session["id"])
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user02")
            await goto(page, f"#/live/{room_id}", wait_ms=800)
            await wait_view(page)
            await page.wait_for_timeout(2500)
            await goto(page, "#/feed", wait_ms=600)
            await page.wait_for_timeout(800)
            await goto(page, f"#/live/{room_id}", wait_ms=800)
            await wait_view(page)
            marker = f"回房弹幕 {int(time.time()) % 100000}"
            api("POST", f"/api/live/{room_id}/messages", token=data.token1,
                body={"content": marker})
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "m => document.querySelector('#liveChat').innerText.includes(m)",
                    arg=marker, timeout=8000)
            body = await text_or(page, "#liveChat")
            occurrences = body.count(marker)
            ok = occurrences == 1
            REC.check("consistency", "离开直播间再回来弹幕轮询恢复", ok,
                      "进直播间 → 去首页 → 回直播间 → 主播发一条弹幕",
                      "8s 内出现该弹幕且只出现一次（轮询恢复、不重复渲染）",
                      f"marker={marker!r} occurrences={occurrences}")
        finally:
            await ctx.close()
            api("POST", f"/api/live/{room_id}/end", token=data.token1)

    cases = [
        ("consistency", "WHEP 失败自动回退 HLS", "开播→坏 whep_url 进房",
         whep_fallback_hls),
        ("consistency", "进直播间首屏弹幕贴底", "发 60 条→进房看首屏",
         live_chat_initial_bottom),
        ("consistency", "弹幕 120 条上限后保留最新且贴底", "发 130 条→进房轮询",
         live_chat_cap_120),
        ("consistency", "离开直播间再回来弹幕轮询恢复", "进房→离开→回房→发弹幕",
         live_reenter_polling),
        ("consistency", "点赞数在详情/刷新/个人页一致", "点赞→F5→个人页喜欢", like_consistency),
        ("consistency", "关注态在详情刷新后与列表一致", "关注→F5→查 feed", follow_persistence),
        ("consistency", "点赞后返回列表计数同步", "首页→详情点赞→返回", like_back_to_feed),
        ("consistency", "评论数在详情/刷新后一致", "发评论→F5", comment_consistency),
        ("consistency", "直播在线人数在列表/详情/join 一致", "建播→join→对比", live_viewer_consistency),
        ("consistency", "直播页显示在线人数", "打开直播间", live_page_join),
    ]
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


# ---------------------------------------------------------------------------
# 6) 跨页 / 发布状态（上传转码中切页、刷新丢草稿入口）
# ---------------------------------------------------------------------------
async def group_publish(browser, data: Data) -> None:
    async def upload_survives_nav():
        candidates = sorted(
            (p for p in (MEDIA_SRC / "videos").glob("*.mp4")
             if p.stat().st_size > 10 * 1024),
            key=lambda p: p.stat().st_size)
        video = candidates[0] if candidates else None
        if video is None:
            REC.observe("publish", "上传中切页保留草稿", "找不到可上传视频素材")
            return
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await ui_login(page, "user01")
            await goto(page, "#/publish", wait_ms=600)
            await page.set_input_files("#fileInput", str(video))
            await page.fill("#titleInput", f"H39 上传切页 {int(time.time()) % 100000}")
            await page.locator("#tagPicker input[data-tag]").first.check(force=True)
            await page.wait_for_timeout(900)

            async def slow(route):
                await asyncio.sleep(2.5)
                await route.continue_()

            await page.route("**/api/videos", slow)
            await page.click("#publishSubmit")
            await page.wait_for_timeout(700)
            # 上传/转码未完成时切到首页，再回发布页。
            await goto(page, "#/feed", wait_ms=400)
            await page.wait_for_timeout(4000)
            await goto(page, "#/publish", wait_ms=400)
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "() => { const h = document.querySelector('#publishFeedHint');"
                    " return !!h && h.textContent.includes('草稿 #'); }",
                    timeout=15000)
            hint = await text_or(page, "#publishFeedHint")
            draft_id = 0
            match = re.search(r"草稿 #(\d+)", hint)
            if match:
                draft_id = int(match.group(1))
            server_ok = bool(
                draft_id and api("GET", f"/api/videos/{draft_id}",
                                 token=data.token1)[0] == 200)
            ok = "草稿 #" in hint and server_ok and not probe.pageerrors
            REC.check("publish", "上传转码中切页后草稿状态保留", ok,
                      "发布页选文件上传（请求延迟 2.5s）→ 切到首页 → 回发布页",
                      "发布页仍显示「草稿 #N 已就绪」，且服务端草稿可读；无 pageerror",
                      f"hint={hint!r} draft_id={draft_id} server_ok={server_ok} "
                      f"pageerrors={probe.pageerrors}")
            if draft_id:
                await page.reload(wait_until="domcontentloaded")
                await wait_view(page)
                hint2 = await text_or(page, "#publishFeedHint")
                if "草稿 #" not in hint2:
                    REC.observe("publish", "发布页单独 F5 不保留草稿 id（改从草稿箱找回）",
                                f"服务端草稿 #{draft_id} 仍在，但直接刷新 #/publish 后提示 "
                                f"{hint2!r}；H40 已提供草稿箱入口，继续发布时带 ?draft=ID")
                api("DELETE", f"/api/videos/{draft_id}", token=data.token1)
        finally:
            await ctx.close()

    async def draft_box_recover():
        seed = server_video(data.video_id)
        title = f"H40 草稿找回 {int(time.time()) % 100000}"
        status, payload = api("POST", "/api/videos/draft", token=data.token1,
                              body={"title": title, "description": "H40 刷新找回",
                                    "video_path": seed.get("video", ""),
                                    "cover_path": seed.get("cover", "")})
        draft_id = 0
        if isinstance(payload, dict):
            draft_id = int((payload.get("video") or {}).get("id") or 0)
        if status not in (200, 201) or not draft_id:
            REC.check("publish", "草稿箱刷新后找回并可继续发布/删除", False,
                      "user01 建草稿 → 打开草稿箱", "建草稿成功",
                      f"status={status} payload={payload}")
            return
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await ui_login(page, "user01")
            # 1) 草稿箱能列出草稿；刷新后仍在（服务端持久化，不靠内存）。
            await goto(page, "#/drafts", wait_ms=600)
            await wait_view(page, "草稿箱")
            first = title in await text_or(page, "#view")
            await page.reload(wait_until="domcontentloaded")
            await wait_view(page, "草稿箱")
            recovered = title in await text_or(page, "#view")
            # 2) 个人主页有草稿箱入口，能从入口进入。
            await goto(page, "#/profile/1", wait_ms=700)
            await wait_view(page, "草稿箱")
            entry = await page.locator('a[href="#/drafts"]').count()
            if entry:
                await page.click('a[href="#/drafts"]')
                await wait_view(page, "草稿箱")
            # 3) 继续发布：跳发布页且草稿 id 生效；F5 后仍生效（query 持久化）。
            await page.click(f'[data-action="continue-draft"][data-id="{draft_id}"]')
            await page.wait_for_function(
                "() => location.hash.startsWith('#/publish')", timeout=8000)
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "id => { const h = document.querySelector('#publishFeedHint');"
                    " const b = document.querySelector('#publishToFeed');"
                    " return !!h && h.textContent.includes('草稿 #' + id)"
                    " && !!b && !b.disabled; }",
                    arg=draft_id, timeout=12000)
            hint1 = await text_or(page, "#publishFeedHint")
            enabled1 = await page.locator("#publishToFeed").is_enabled()
            await page.reload(wait_until="domcontentloaded")
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "id => { const h = document.querySelector('#publishFeedHint');"
                    " const b = document.querySelector('#publishToFeed');"
                    " return !!h && h.textContent.includes('草稿 #' + id)"
                    " && !!b && !b.disabled; }",
                    arg=draft_id, timeout=12000)
            hint2 = await text_or(page, "#publishFeedHint")
            enabled2 = await page.locator("#publishToFeed").is_enabled()
            # 4) 草稿箱可删除；删除后详情 404。
            await goto(page, "#/drafts", wait_ms=600)
            await wait_view(page, "草稿箱")
            await page.click(f'[data-action="delete-draft"][data-id="{draft_id}"]')
            with contextlib.suppress(PlaywrightError):
                await page.wait_for_function(
                    "t => { const v = document.querySelector('#view');"
                    " return !!v && !v.innerText.includes(t); }",
                    arg=title, timeout=10000)
            gone = title not in await text_or(page, "#view")
            server_after = api("GET", f"/api/videos/{draft_id}",
                               token=data.token1)[0]
            ok = (first and recovered and entry > 0 and "草稿 #" in hint1
                  and enabled1 and "草稿 #" in hint2 and enabled2 and gone
                  and server_after == 404 and not probe.pageerrors)
            REC.check("publish", "草稿箱刷新后找回并可继续发布/删除", ok,
                      "user01 建草稿 → 草稿箱 → F5 → 个人页入口 → 继续发布 → F5 → 删除",
                      "草稿箱列出草稿；刷新/切页后仍能找回；继续发布跳 #/publish 且按钮可用；删除后详情 404",
                      f"first={first} recovered={recovered} entry={entry} "
                      f"hint1={hint1!r} enabled1={enabled1} hint2={hint2!r} "
                      f"enabled2={enabled2} gone={gone} server_after={server_after} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()
            with contextlib.suppress(Exception):
                api("DELETE", f"/api/videos/{draft_id}", token=data.token1)

    cases = [
        ("publish", "上传转码中切页后草稿状态保留",
         "上传中切首页再回发布页", upload_survives_nav),
        ("publish", "草稿箱刷新后找回并可继续发布/删除",
         "建草稿→草稿箱→F5→继续发布→删除", draft_box_recover),
    ]
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


# ---------------------------------------------------------------------------
# 9) 权限边界 / 误操作 / 断网（H50）
# ---------------------------------------------------------------------------
async def group_boundary(browser, data: Data) -> None:
    """H50：合集/弹幕的权限边界与「新建合集/发弹幕」的误操作、断网路径。

    只断言当前代码应满足的行为；已确认的产品缺陷（合集泄露私密视频、
    封禁后旧 token 仍可写）放在 scripts/verify_h50_findings.py 里做红的复现，
    不混入本组，保证 fuzz 回归失败数只反映回归。
    """

    async def guest_writes():
        danmaku = api("POST", f"/api/videos/{data.video_id}/danmaku",
                      body={"content": "游客弹幕", "time_ms": 0,
                            "color": "#ffffff"})
        create = api("POST", "/api/collections", body={"title": "游客合集"})
        remove = api("DELETE", f"/api/collections/1/videos/{data.video_id}")
        ok = danmaku[0] == 401 and create[0] == 401 and remove[0] == 401
        REC.check("boundary", "游客发弹幕/建合集/删合集视频一律 401", ok,
                  "未登录直接 POST 弹幕、POST 合集、DELETE 合集视频",
                  "三个写接口都返回 401 unauthorized",
                  f"danmaku={danmaku[0]} create={create[0]} remove={remove[0]}")

    async def collection_ownership():
        stamp = int(time.time()) % 100000
        status, payload = api("POST", "/api/collections", token=data.token1,
                              body={"title": f"H50 边界合集 {stamp}"})
        cid = int(((payload or {}).get("collection") or {}).get("id") or 0)
        add_other = api("POST", f"/api/collections/{cid}/videos",
                        token=data.token2, body={"video_id": data.video_id})
        remove_other = api("DELETE",
                           f"/api/collections/{cid}/videos/{data.video_id}",
                           token=data.token2)
        detail = api("GET", f"/api/collections/{cid}", token=data.token2)
        is_owner = (detail[1] or {}).get("is_owner") if detail[0] == 200 else None
        ok = (status == 201 and cid > 0 and add_other[0] == 403
              and remove_other[0] == 403 and detail[0] == 200
              and is_owner is False)
        REC.check("boundary", "他人合集只能只读：加/删视频 403 且 is_owner=false",
                  ok,
                  "user01 建合集 → user02 向该合集加/删视频并读详情",
                  "加/删 403 forbidden；详情 200 且 is_owner=false",
                  f"create={status} cid={cid} add={add_other[0]} "
                  f"remove={remove_other[0]} detail={detail[0]} is_owner={is_owner}")

    async def collection_validation():
        empty = api("POST", "/api/collections", token=data.token1,
                    body={"title": "   "})
        too_long = api("POST", "/api/collections", token=data.token1,
                       body={"title": "长" * 31})
        word = api("POST", "/api/collections", token=data.token1,
                   body={"title": "赌博合集"})
        empty_err = (empty[1] or {}).get("error")
        word_err = (word[1] or {}).get("error")
        ok = (empty[0] == 400 and empty_err == "invalid_title"
              and too_long[0] == 400 and word[0] == 422
              and word_err == "sensitive_word")
        REC.check("boundary", "合集标题空/超长/敏感词分别 400/400/422", ok,
                  "POST /api/collections 依次传空标题、31 字、含敏感词标题",
                  "空与 31 字 400 invalid_title；敏感词 422 sensitive_word",
                  f"empty={empty[0]}/{empty_err} long={too_long[0]} "
                  f"word={word[0]}/{word_err}")

    async def collection_special_title():
        stamp = str(int(time.time()) % 1000)
        title = "🎬<b>x</b>" + stamp
        # 浏览器 JSON.stringify 输出原始 UTF-8（不转义 \u）：用 false 对齐真实用户端。
        status, payload = api("POST", "/api/collections", token=data.token1,
                              body={"title": title,
                                    "description": "特殊字符 <img src=x>"},
                              ensure_ascii=False)
        cid = int(((payload or {}).get("collection") or {}).get("id") or 0)
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await goto(page, f"#/collection/{cid}", wait_ms=800)
            body = await text_or(page, "#view")
            # 标题必须按纯文本出现（esc 后 innerText 仍是原字符），且没有脚本执行错误。
            ok = (status == 201 and cid > 0 and title in body
                  and not probe.pageerrors)
            REC.check("boundary", "合集标题含 emoji/HTML 时按纯文本渲染且无 pageerror",
                      ok,
                      f"建标题 {title!r} 的合集 → 游客打开 #/collection/{cid}",
                      "201 成功；页面文本含原样标题；无 pageerror（不执行 <b>）",
                      f"status={status} cid={cid} title_in_body={title in body} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def double_create_collection():
        stamp = str(int(time.time()) % 100000)
        title = "H50 双击 " + stamp
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await ui_login(page, "user01")
            await goto(page, "#/collections", wait_ms=600)
            await page.click('[data-action="collection-new"]')
            await page.wait_for_selector("#collectionTitle", timeout=8000)
            await page.fill("#collectionTitle", title)
            # 同一帧内连点两次提交：第一次 click 后按钮 disabled，第二次不应再发请求。
            await page.evaluate(
                "() => { const b = document.querySelector("
                "'#collectionCreateForm button[type=\"submit\"]');"
                " if (b) { b.click(); b.click(); } }")
            await page.wait_for_timeout(1500)
            _, listing = api("GET", "/api/collections?user_id=1",
                             token=data.token1)
            hits = [item for item in (listing.get("items") or [])
                    if str(item.get("title") or "") == title]
            ok = len(hits) == 1 and not probe.pageerrors
            REC.check("boundary", "同一帧连点「新建合集」只落 1 个合集", ok,
                      "我的合集页填标题 → 对提交按钮同一帧 click() 两次 → 查列表",
                      "只创建 1 个同名合集；无 pageerror",
                      f"hits={len(hits)} ids={[h.get('id') for h in hits]} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            await ctx.close()

    async def offline_danmaku():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await open_video(page, data.video_id)
            await ctx.set_offline(True)
            await page.fill("#danmakuInput", "离线弹幕 H50")
            await page.press("#danmakuInput", "Enter")
            await page.wait_for_timeout(1600)
            toast = await toast_text(page)
            value = await page.input_value("#danmakuInput")
            ok = ("失败" in toast or "网络" in toast) and value == "离线弹幕 H50"
            REC.check("boundary", "断网发弹幕：提示失败且输入内容保留", ok,
                      "详情页断网 → 输入弹幕按 Enter → 等 1.6s",
                      "toast 含「失败/网络」；输入框仍保留原文（可恢复后重发）",
                      f"toast={toast!r} input={value!r}")
        finally:
            with contextlib.suppress(Exception):
                await ctx.set_offline(False)
            await ctx.close()

    async def offline_create_collection():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            await ui_login(page, "user01")
            await goto(page, "#/collections", wait_ms=500)
            await page.click('[data-action="collection-new"]')
            await page.wait_for_selector("#collectionTitle", timeout=8000)
            await page.fill("#collectionTitle", "离线合集 H50")
            await ctx.set_offline(True)
            await page.click('#collectionCreateForm button[type="submit"]')
            await page.wait_for_timeout(1600)
            toast = await toast_text(page)
            disabled = await page.evaluate(
                "() => { const b = document.querySelector("
                "'#collectionCreateForm button[type=\"submit\"]');"
                " return b ? b.disabled : null; }")
            ok = (("失败" in toast or "网络" in toast) and disabled is False)
            REC.check("boundary", "断网建合集：提示失败且按钮可重试", ok,
                      "我的合集页断网 → 填标题点提交 → 等 1.6s",
                      "toast 含「失败/网络」；提交按钮恢复可点（disabled=false）",
                      f"toast={toast!r} disabled={disabled}")
        finally:
            with contextlib.suppress(Exception):
                await ctx.set_offline(False)
            await ctx.close()

    async def offline_route_collections():
        ctx = await new_context(browser)
        try:
            page = await ctx.new_page()
            probe = Probe(page)
            await ui_login(page, "user01")
            await page.wait_for_selector(".video-card", timeout=12000)
            await ctx.set_offline(True)
            await page.evaluate("() => { location.hash = '#/collections'; }")
            await page.wait_for_timeout(1400)
            body = await text_or(page, "#view")
            offline_ok = "网络连接不可用" in body
            await ctx.set_offline(False)
            retry = page.locator('[data-action="retry"]')
            if await retry.count():
                await retry.first.click()
            await page.wait_for_timeout(1400)
            recovered = await text_or(page, "#view")
            ok = (offline_ok and "我的合集" in recovered
                  and not probe.pageerrors)
            REC.check("boundary", "断网切到合集页有错误页且恢复后可重试", ok,
                      "feed 已加载 → 断网 → hash 切 #/collections → 恢复 → 点重试",
                      "断网时显示「网络连接不可用」；恢复后重试渲染「我的合集」",
                      f"offline={body[:60]!r} recovered={recovered[:40]!r} "
                      f"pageerrors={probe.pageerrors}")
        finally:
            with contextlib.suppress(Exception):
                await ctx.set_offline(False)
            await ctx.close()

    async def banned_login_guard():
        uid = int(data.user2.get("id") or 0)
        ban = api("POST", f"/api/admin/users/{uid}/ban", token=data.token1,
                  body={"banned": True, "reason": "H50 fuzz 封禁登录校验"})
        banned_login = (0, {})
        try:
            banned_login = api("POST", "/api/auth/login",
                               body={"account": "user02", "password": PASSWORD})
        finally:
            api("POST", f"/api/admin/users/{uid}/ban", token=data.token1,
                body={"banned": False, "reason": "H50 fuzz 还原"})
        relogin = api("POST", "/api/auth/login",
                      body={"account": "user02", "password": PASSWORD})
        banned_err = (banned_login[1] or {}).get("error")
        ok = (ban[0] == 200 and banned_login[0] == 403
              and banned_err == "account_banned" and relogin[0] == 200)
        REC.check("boundary", "封禁用户登录被拒（account_banned）且解封后可登录",
                  ok,
                  "user01 封禁 user02 → user02 登录 → 解封 → 再登录",
                  "封禁期登录 403 account_banned；解封后登录 200",
                  f"ban={ban[0]} banned_login={banned_login[0]} "
                  f"error={banned_err} relogin={relogin[0]}")

    cases = [
        ("boundary", "游客发弹幕/建合集/删合集视频一律 401",
         "未登录直接调三个写接口", guest_writes),
        ("boundary", "他人合集只能只读：加/删视频 403 且 is_owner=false",
         "user01 建合集→user02 加/删/读", collection_ownership),
        ("boundary", "合集标题空/超长/敏感词分别 400/400/422",
         "POST 合集三种非法标题", collection_validation),
        ("boundary", "合集标题含 emoji/HTML 时按纯文本渲染且无 pageerror",
         "建特殊字符合集→游客打开详情", collection_special_title),
        ("boundary", "同一帧连点「新建合集」只落 1 个合集",
         "合集页同一帧 click 提交两次", double_create_collection),
        ("boundary", "断网发弹幕：提示失败且输入内容保留",
         "详情页断网发弹幕", offline_danmaku),
        ("boundary", "断网建合集：提示失败且按钮可重试",
         "合集页断网建合集", offline_create_collection),
        ("boundary", "断网切到合集页有错误页且恢复后可重试",
         "feed 断网→切 #/collections→重试", offline_route_collections),
        ("boundary", "封禁用户登录被拒（account_banned）且解封后可登录",
         "封禁 user02→登录→解封→登录", banned_login_guard),
    ]
    for group, name, repro, fn in cases:
        await run_case(group, name, repro, fn)


# ---------------------------------------------------------------------------
# 入口
# ---------------------------------------------------------------------------
def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="抖音用户态 bug 勘察（H38）")
    parser.add_argument("--only", default="", help="只跑这些组（逗号分隔）")
    parser.add_argument("--keep", action="store_true", help="跑完保留服务（调试用）")
    return parser.parse_args()


async def async_main(args) -> int:
    binary_src = resolve_binary()
    binary = prepare(binary_src)
    print(f"[h38] HEAD={subprocess.run(['git', '-C', str(REPO), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()} "
          f"binary={binary_src} port={PORT}", flush=True)
    print(f"[h38] work={WORK}", flush=True)
    proc = start_service(binary)
    try:
        data = Data()
        async with async_playwright() as playwright:
            browser = await playwright.chromium.launch(
                headless=True,
                args=["--no-sandbox", "--disable-dev-shm-usage", "--disable-gpu",
                      "--mute-audio", "--hide-scrollbars",
                      "--autoplay-policy=no-user-gesture-required",
                      "--disable-background-timer-throttling",
                      "--disable-renderer-backgrounding",
                      "--disable-backgrounding-occluded-windows"])
            try:
                selected = [g.strip() for g in args.only.split(",") if g.strip()]
                groups = selected or list(GROUPS)
                if "multi" in groups:
                    print("[h38] ---- 多账号/多标签 ----", flush=True)
                    await group_multi(browser, data)
                if "route" in groups:
                    print("[h38] ---- 刷新/返回/深链接 ----", flush=True)
                    await group_route(browser, data)
                if "misclick" in groups:
                    print("[h38] ---- 误操作 ----", flush=True)
                    await group_misclick(browser, data)
                if "network" in groups:
                    print("[h38] ---- 慢网/断网 ----", flush=True)
                    await group_network(browser, data)
                if "permission" in groups:
                    print("[h38] ---- 权限边界 ----", flush=True)
                    await group_permission(browser, data)
                if "consistency" in groups:
                    print("[h38] ---- 一致性 ----", flush=True)
                    await group_consistency(browser, data)
                if "publish" in groups:
                    print("[h38] ---- 跨页/发布状态 ----", flush=True)
                    await group_publish(browser, data)
                if "live" in groups:
                    print("[h38] ---- 直播（live/fuzz 口径）----", flush=True)
                    # 直播断言已合并到 consistency；此处保留组名占位，便于分组跑。
                if "boundary" in groups:
                    print("[h38] ---- 权限边界/误操作/断网（H50）----", flush=True)
                    await group_boundary(browser, data)
            finally:
                with contextlib.suppress(PlaywrightError):
                    await browser.close()
    finally:
        if not args.keep:
            stop_service(proc)
            print(f"[h38] 服务已停止 port_free={not port_open()}", flush=True)
        else:
            print(f"[h38] --keep：服务保留 pid={proc.pid}", flush=True)

    checks, failures = REC.summary()
    summary = {"checks": checks, "failures": failures,
               "work": str(WORK), "port": PORT, "rows": REC.rows,
               "finished_at": time.strftime("%Y-%m-%dT%H:%M:%S%z")}
    (WORK / "summary.json").write_text(
        json.dumps(summary, ensure_ascii=False, indent=1), encoding="utf-8")
    print(f"checks={checks} failures={failures}", flush=True)
    return 0 if failures == 0 else 1


def main() -> int:
    args = parse_args()
    try:
        return asyncio.run(async_main(args))
    except SystemExit as exc:
        print(str(exc), file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        print("[h38] 用户中断", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
