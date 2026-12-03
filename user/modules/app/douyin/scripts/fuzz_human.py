#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H1 抖音「人类态」模糊测试器（Playwright async，单进程）。

目标：用真实用户会做的混乱/无意义/破坏性操作压测前端，收集
`pageerror` / `console.error` / HTTP>=400 / 导航失败 / 白屏 / `video.error`，
输出每轮统计 + 去重后的异常清单（含触发前 3 个行为与复现步骤）。

隔离（参考 scripts/_test_isolation.py 与 verify_g0.py）：
  - 独立端口 30160；工作目录 /var/tmp/douyin-h1；
  - DB 用 SQLite backup API 从 data/douyin.db 取 WAL 一致快照；
  - media overlay：videos 硬链接，其余软链，replays 独立空目录；
  - static/schema/二进制在启动时快照到工作目录，保证 10 轮跑在同一版本上；
  - 二进制改名 douyin-h1，只按 pid 文件 + cmdline（douyin-h1 + 本目录 config）
    精确停止，绝不 pkill -x，不碰常驻 30080；
  - 每轮新建 browser context（清 cookie/localStorage），轮间不共享登录态。

测试环境说明（报告里必须写明）：
  - DOUYIN_RATE_LIMIT=0 关闭限流：否则 5 次/分钟登录限制会制造大量 429，
    淹没真正的产品缺陷；限流本身不在本测试目标内。
  - 不授予摄像头/麦克风权限：getUserMedia 快速失败，避免把 H1 的假流推到
    常驻 MediaMTX（8889）污染 30080 的演示画面；同时覆盖「无摄像头开播」路径。

用法（cwd 任意，脚本按 __file__ 定位仓库）：
  python3 user/modules/app/douyin/scripts/fuzz_human.py --rounds 10 --actions 100
  python3 .../fuzz_human.py --rounds 1 --actions 12          # 冒烟
输出：每轮 `round=N actions=100 errors=K http4xx=M`，结尾去重异常清单与
`FAILURES=N`；明细写入 /var/tmp/douyin-h1/summary.json，截图在 shots/。
退出码：0=无硬异常；1=有硬异常；2=环境/启动失败。
"""
from __future__ import annotations

import argparse
import asyncio
import contextlib
import hashlib
import json
import os
import random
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
from collections import Counter, OrderedDict, deque
from urllib.parse import urlsplit
from contextlib import suppress
from pathlib import Path

from playwright.async_api import Error as PlaywrightError
from playwright.async_api import TimeoutError as PlaywrightTimeout
from playwright.async_api import async_playwright

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]          # user/modules/app/douyin
REPO = ROOT.parents[3]                             # 仓库根
WORK = Path(os.environ.get("H1_WORK", "/var/tmp/douyin-h1"))
PORT = int(os.environ.get("H1_PORT", "30160"))
BASE = os.environ.get("H1_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
SHOTS = WORK / "shots"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_SRC = ROOT / "static"
SCHEMA_SRC = ROOT / "store/schema.sql"
PASSWORD = "Passw0rd!"
LIVE_TITLE = "人类态测试直播"
PAGE_TIMEOUT = 8000
ACTION_TIMEOUT = 18.0

NICKNAMES = {"user01": "山野小食光", "user02": "背包客阿远"}

# console.error 噪声白名单：资源 4xx/5xx 由 response 事件统一记录；
# 快速刷新导致的 ERR_ABORTED 是浏览器行为，不是产品异常。
CONSOLE_IGNORE = (
    "Failed to load resource",       # 全部交给 response/requestfailed 记录
    "favicon",
    "ERR_ABORTED",
    "AbortError",
    "ResizeObserver loop",
)

# 明显是媒体资源的 URL：封面/视频/切片 404 不计硬错误（数据问题单独看）。
MEDIA_URL_RE = re.compile(r"/media/|/favicon|\.(?:mp4|webm|mov|jpg|jpeg|png|gif|m3u8|ts|m4s|vtt)(?:\?|$)")

INIT_SCRIPT = """
(() => {
  window.__h1VideoErrors = [];
  window.__h1Rejections = [];
  window.addEventListener('error', (event) => {
    const t = event.target;
    if (t && t.tagName === 'VIDEO') {
      window.__h1VideoErrors.push({
        src: String(t.currentSrc || t.src || ''),
        code: t.error ? t.error.code : -1,
      });
    }
  }, true);
  window.addEventListener('unhandledrejection', (event) => {
    const r = event.reason;
    let text = '';
    try { text = String((r && (r.stack || r.message)) || r); } catch (e) { text = 'unknown'; }
    window.__h1Rejections.push(text.slice(0, 500));
  });
})();
"""


# ---------------------------------------------------------------------------
# 基础工具
# ---------------------------------------------------------------------------
def sha256_file(path: Path) -> str:
    try:
        digest = hashlib.sha256()
        with path.open("rb") as handle:
            for chunk in iter(lambda: handle.read(1 << 20), b""):
                digest.update(chunk)
        return digest.hexdigest()[:16]
    except OSError:
        return "missing"


def git_head() -> str:
    try:
        out = subprocess.run(["git", "-C", str(REPO), "rev-parse", "HEAD"],
                             capture_output=True, text=True, timeout=10)
        return out.stdout.strip() or "unknown"
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def resolve_binary() -> Path:
    env = os.environ.get("H1_BIN")
    if env:
        path = Path(env)
        if path.is_file():
            return path
        raise SystemExit(f"[h1] H1_BIN 不存在: {path}")
    candidates = [p for p in REPO.glob(".build-*/user/modules/app/douyin/douyin")
                  if p.is_file() and not re.search(r"asan|tsan|tests|clean", str(p))]
    if not candidates:
        raise SystemExit("[h1] 找不到 douyin 二进制；请先构建或设置 H1_BIN")
    candidates.sort(key=lambda p: p.stat().st_mtime, reverse=True)
    return candidates[0]


def port_open(port: int = PORT) -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.4)
        return sock.connect_ex(("127.0.0.1", port)) == 0


def health(base: str = BASE, timeout: float = 1.5) -> bool:
    try:
        with urllib.request.urlopen(base + "/healthz", timeout=timeout) as resp:
            return resp.status == 200
    except Exception:
        return False


def api(method: str, path: str, token: str = "", body=None,
        timeout: float = 10.0, xff: str = "10.88.0.9") -> tuple[int, dict]:
    data = json.dumps(body).encode("utf-8") if body is not None else None
    req = urllib.request.Request(BASE + path, method=method, data=data)
    req.add_header("Content-Type", "application/json")
    req.add_header("X-Forwarded-For", xff)
    if token:
        req.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = resp.read().decode("utf-8", "replace")
            return resp.status, (json.loads(raw) if raw else {})
    except urllib.error.HTTPError as exc:
        raw = exc.read().decode("utf-8", "replace")
        try:
            return exc.code, (json.loads(raw) if raw else {})
        except json.JSONDecodeError:
            return exc.code, {"raw": raw[:200]}
    except Exception as exc:  # noqa: BLE001 - 网络失败返回空对象，由调用方判断
        return 0, {"error": str(exc)}


def login_api(account: str, xff: str) -> str:
    status, data = api("POST", "/api/auth/login",
                       body={"account": account, "password": PASSWORD}, xff=xff)
    if status != 200 or not data.get("token"):
        raise RuntimeError(f"[h1] API 登录 {account} 失败: {status} {data}")
    return data["token"]


def db_counts(path: Path) -> dict:
    """统计关键表行数，用于证明模糊测试真的产生了行为（不是空跑）。"""
    counts = {}
    tables = ("users", "videos", "comments", "live_sessions", "live_messages",
              "reports", "direct_messages")
    try:
        conn = sqlite3.connect(f"file:{path}?mode=ro", uri=True, timeout=10)
        try:
            for table in tables:
                try:
                    counts[table] = conn.execute(
                        f"SELECT COUNT(*) FROM {table}").fetchone()[0]
                except sqlite3.Error:
                    counts[table] = -1
            try:
                counts["live_now"] = conn.execute(
                    "SELECT COUNT(*) FROM live_sessions WHERE status='live'"
                ).fetchone()[0]
            except sqlite3.Error:
                counts["live_now"] = -1
        finally:
            conn.close()
    except sqlite3.Error as exc:
        counts["error"] = str(exc)
    return counts


# ---------------------------------------------------------------------------
# 隔离服务（只按 cmdline 精确停止，绝不 pkill）
# ---------------------------------------------------------------------------
def stop_previous() -> None:
    marker_config = str(WORK / "config.ini").encode()
    candidates: set[int] = set()
    pid_file = WORK / "server.pid"
    if pid_file.exists():
        with suppress(ValueError):
            candidates.add(int(pid_file.read_text().strip()))
        pid_file.unlink(missing_ok=True)
    proc_root = Path("/proc")
    if proc_root.is_dir():
        for entry in proc_root.iterdir():
            if not entry.name.isdigit():
                continue
            cmd = entry / "cmdline"
            with suppress(OSError):
                raw = cmd.read_bytes()
                if b"douyin-h1" in raw and marker_config in raw:
                    candidates.add(int(entry.name))
    for pid in candidates:
        cmdline = Path(f"/proc/{pid}/cmdline")
        if not cmdline.exists():
            continue
        raw = cmdline.read_bytes()
        if not (b"douyin-h1" in raw and marker_config in raw):
            continue
        with suppress(ProcessLookupError):
            os.kill(pid, signal.SIGTERM)
        for _ in range(40):
            if not cmdline.exists():
                break
            time.sleep(0.1)
        if cmdline.exists():
            with suppress(ProcessLookupError):
                os.kill(pid, signal.SIGKILL)
            time.sleep(0.2)


def snapshot_static() -> Path:
    """把 static 关键文件快照进 WORK，避免 10 轮期间被并行 agent 改 app.js。"""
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
        raise SystemExit(f"[h1] 找不到 DB: {DB_SRC}")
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

    # media overlay：videos 硬链接（省空间且不会被写穿），其余软链；replays 独立。
    media = WORK / "media"
    media.mkdir()
    if MEDIA_SRC.is_dir():
        for entry in MEDIA_SRC.iterdir():
            dst_entry = media / entry.name
            if entry.name == "videos" and entry.is_dir():
                dst_entry.mkdir()
                for item in entry.iterdir():
                    if item.is_file():
                        with suppress(OSError):
                            os.link(item, dst_entry / item.name)
                    elif item.is_dir():
                        dst_entry.joinpath(item.name).symlink_to(
                            item, target_is_directory=True)
            elif entry.is_dir() and entry.name == "replays":
                continue
            else:
                dst_entry.symlink_to(entry, target_is_directory=entry.is_dir())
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
        encoding="utf-8",
    )
    binary = WORK / "douyin-h1"
    shutil.copy2(binary_src, binary)
    binary.chmod(0o755)
    return binary


def start_service(binary: Path):
    if port_open():
        stop_previous()
        if port_open():
            raise SystemExit(f"[h1] 端口 {PORT} 被其他进程占用，拒绝复用（不 pkill）")
    log_path = WORK / "server.log"
    env = dict(os.environ, DOUYIN_ADMIN_USERS="user01", DOUYIN_RATE_LIMIT="0")
    with log_path.open("wb") as log:
        proc = subprocess.Popen(
            [str(binary), "--serve", "--config", str(WORK / "config.ini")],
            cwd=str(ROOT), env=env, stdout=log, stderr=subprocess.STDOUT,
            start_new_session=True)
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(100):
        if proc.poll() is not None:
            raise SystemExit(f"[h1] 服务启动失败，见 {log_path}")
        if health():
            return proc
        time.sleep(0.2)
    stop_service(proc)
    raise SystemExit(f"[h1] 服务 20s 内未就绪，见 {log_path}")


def stop_service(proc) -> None:
    if proc is None:
        return
    with suppress(ProcessLookupError):
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    try:
        proc.wait(timeout=8)
    except subprocess.TimeoutExpired:
        with suppress(ProcessLookupError):
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
    (WORK / "server.pid").unlink(missing_ok=True)


def cleanup_live_rooms(token: str) -> int:
    """把副本里历史遗留的 live 房间全部结束，让每轮起点可复现。"""
    _, data = api("GET", "/api/live/rooms?limit=100", token=token)
    ended = 0
    for room in data.get("items", []):
        if room.get("status") == "live":
            api("POST", f"/api/live/{room['id']}/end", token=token, timeout=20)
            ended += 1
    return ended


# ---------------------------------------------------------------------------
# 异常收集（按根因去重）
# ---------------------------------------------------------------------------
def norm_text(text: str, limit: int = 300) -> str:
    value = str(text or "")
    value = re.sub(r"\s+", " ", value).strip()
    value = re.sub(r"\b\d+\b", "{n}", value)
    value = re.sub(r"[0-9a-f]{16,}", "{hex}", value)
    return value[:limit]


def norm_url(url: str) -> str:
    """只保留 path，数字 id 归一；不做数字全替换（否则状态码/端口也会被吃掉）。"""
    raw = str(url or "")
    path = urlsplit(raw).path if "://" in raw else raw.split("?", 1)[0]
    path = re.sub(r"/\d+(?=/|$)", "/{id}", path)
    return path[:160]


class Sink:
    """全局异常池：事件计数 + 按 (类型, 归一化文本) 去重成根因组。"""

    def __init__(self) -> None:
        self.groups: "OrderedDict[tuple, dict]" = OrderedDict()
        self.round = 0
        self.action = 0
        self.behavior = ""
        self.prev: list[str] = []
        self.recent: deque[str] = deque(maxlen=3)
        self.round_hard = 0
        self.round_soft = 0
        self.round_state = 0
        self.total_hard = 0
        self.total_soft = 0
        self.total_state = 0
        self.events = 0
        self.label = "main"

    def begin(self, name: str, action_no: int, label: str = "main") -> None:
        self.behavior = name
        self.action = action_no
        self.prev = list(self.recent)
        self.label = label

    def end(self) -> None:
        if self.behavior:
            self.recent.append(self.behavior)
        self.behavior = ""

    def record(self, kind: str, detail: str, severity: str, *,
               label: str = "", url: str = "", status: int = 0,
               method: str = "") -> None:
        if kind == "http":
            # status/method/path 已结构化，不能再走 norm_text（会把数字换成 {n}）。
            detail = f"{status} {method} {norm_url(url)}".strip()
        else:
            detail = norm_text(detail)
        if not detail:
            return
        self.events += 1
        if severity == "hard":
            self.round_hard += 1
            self.total_hard += 1
        elif severity == "state":
            self.round_state += 1
            self.total_state += 1
        else:
            self.round_soft += 1
            self.total_soft += 1
        key = (kind, severity, detail)
        group = self.groups.get(key)
        if group is None:
            group = {
                "kind": kind, "severity": severity, "detail": detail,
                "count": 0, "round": self.round, "action": self.action,
                "behavior": self.behavior, "prev": list(self.prev),
                "label": label or self.label, "url": url, "status": status,
                "method": method, "rounds": set(), "shot": "",
            }
            self.groups[key] = group
            print(f"[new][{severity}] {kind}: {detail[:160]} "
                  f"(round={self.round} action#{self.action} {self.behavior})",
                  flush=True)
        group["count"] += 1
        group["rounds"].add(self.round)

    def hard_groups(self) -> list[dict]:
        return [g for g in self.groups.values() if g["severity"] == "hard"]

    def soft_groups(self) -> list[dict]:
        return [g for g in self.groups.values() if g["severity"] == "soft"]

    def state_groups(self) -> list[dict]:
        return [g for g in self.groups.values() if g["severity"] == "state"]


# ---------------------------------------------------------------------------
# 人类态行为库
# ---------------------------------------------------------------------------
class Fuzz:
    def __init__(self, browser, sink: Sink, rng: random.Random, args):
        self.browser = browser
        self.sink = sink
        self.rng = rng
        self.args = args
        self.page = None
        self.peer = None
        self.ctx_main = None
        self.ctx_peer = None
        self.actions_done = 0
        self.round_no = 0
        self.rooms: list[int] = []
        self.main_user = ""
        self.peer_user = ""
        self.api_token = ""
        self.video_id = 0
        self.switch_seq = 0
        self.action_counts: Counter = Counter()
        self.round_elapsed = 0.0

    # ---------------- 页面/监控 ----------------
    def attach(self, page, label: str) -> None:
        def on_pageerror(error):
            text = str(error)
            if any(token in text for token in ("AbortError", "ResizeObserver loop")):
                self.sink.record("pageerror", text, "soft", label=label, url=page.url)
            else:
                self.sink.record("pageerror", text, "hard", label=label, url=page.url)

        def on_console(msg):
            if msg.type != "error":
                return
            text = msg.text or ""
            if any(token in text for token in CONSOLE_IGNORE):
                return
            location = getattr(msg, "location", None) or {}
            url = location.get("url", "") if isinstance(location, dict) else ""
            self.sink.record("console", text, "hard", label=label, url=url)

        def on_response(response):
            status = response.status
            if status < 400:
                return
            url = response.url
            if MEDIA_URL_RE.search(url):
                return
            method = ""
            with suppress(Exception):
                method = response.request.method
            severity = "hard" if status >= 500 else "soft"
            self.sink.record(
                "http", f"{status} {method} {norm_url(url)}", severity,
                label=label, url=url, status=status, method=method)

        def on_requestfailed(request):
            failure = getattr(request, "failure", None) or ""
            failure = str(failure)
            if "ERR_ABORTED" in failure:
                return
            if request.resource_type == "document":
                self.sink.record("nav", f"{failure} {request.url}", "hard",
                                 label=label, url=request.url)
            elif request.resource_type in ("xhr", "fetch"):
                self.sink.record("reqfail", f"{failure} {norm_url(request.url)}",
                                 "soft", label=label, url=request.url)

        async def on_dialog(dialog):
            self.sink.record("dialog", f"{dialog.type}: {dialog.message}", "soft",
                             label=label)
            with suppress(PlaywrightError):
                await dialog.accept()

        page.on("pageerror", on_pageerror)
        page.on("console", on_console)
        page.on("response", on_response)
        page.on("requestfailed", on_requestfailed)
        page.on("dialog", lambda dialog: asyncio.ensure_future(on_dialog(dialog)))

    async def probe_page(self, page, label: str) -> None:
        if page is None or page.is_closed():
            return
        try:
            data = await page.evaluate("""() => {
              const videos = window.__h1VideoErrors || [];
              window.__h1VideoErrors = [];
              const rejects = window.__h1Rejections || [];
              window.__h1Rejections = [];
              return {
                videos: videos,
                rejects: rejects,
                text: document.body ? document.body.innerText.trim().length : 0,
                hash: location.hash || '',
              };
            }""")
        except PlaywrightError:
            return
        for item in data.get("videos", []):
            code = int(item.get("code", -1) or -1)
            severity = "soft" if code == 1 else "hard"
            self.sink.record("video", f"video.error code={code} src={item.get('src', '')}",
                             severity, label=label, url=page.url)
        for text in data.get("rejects", []):
            if any(token in text for token in
                   ("AbortError", "play() request", "The play() request")):
                continue
            self.sink.record("reject", text, "hard", label=label, url=page.url)
        if int(data.get("text", 0)) == 0 and page.url.startswith(BASE):
            await page.wait_for_timeout(350)
            with suppress(PlaywrightError):
                length = await page.evaluate(
                    "() => document.body ? document.body.innerText.trim().length : 0")
                if int(length) == 0:
                    self.sink.record("white", f"白屏 hash={data.get('hash', '')}",
                                     "hard", label=label, url=page.url)

    async def probe_all(self) -> None:
        await self.probe_page(self.page, "main")
        await self.probe_page(self.peer, "peer")

    async def capture_pending(self) -> None:
        for index, group in enumerate(self.sink.hard_groups()):
            if group["shot"]:
                continue
            page = self.peer if group["label"] == "peer" else self.page
            if page is None or page.is_closed():
                return
            path = SHOTS / f"r{group['round']}-g{index + 1}-{group['kind']}.png"
            with suppress(PlaywrightError):
                await page.screenshot(path=str(path), timeout=4000)
                group["shot"] = str(path)
            return

    # ---------------- 基础动作 ----------------
    async def settle(self, page=None, timeout: int = 2600) -> None:
        page = page or self.page
        try:
            await page.wait_for_function(
                "() => { const v = document.querySelector('#view');"
                " return v && v.innerText.trim().length > 12; }", timeout=timeout)
        except PlaywrightError:
            pass
        with suppress(PlaywrightError):
            await page.wait_for_timeout(110)

    async def go(self, path: str, page=None) -> None:
        page = page or self.page
        if not page.url.startswith(BASE):
            await page.goto(BASE + path, wait_until="domcontentloaded",
                            timeout=PAGE_TIMEOUT)
        else:
            current = ""
            with suppress(PlaywrightError):
                current = await page.evaluate("() => location.hash || ''")
            if current != path:
                with suppress(PlaywrightError):
                    await page.evaluate("(hash) => { location.hash = hash; }", path)
        await self.settle(page)

    async def has(self, selector: str, page=None) -> bool:
        page = page or self.page
        try:
            return await page.locator(selector).count() > 0
        except PlaywrightError:
            return False

    async def click(self, selector: str, page=None, timeout: int = 2500,
                    force: bool = False) -> None:
        page = page or self.page
        await page.locator(selector).first.click(timeout=timeout, force=force)

    async def is_logged_in(self, page=None) -> bool:
        page = page or self.page
        try:
            return bool(await page.evaluate(
                "() => { const e = document.querySelector('#authEntry');"
                " return Boolean(e && e.dataset.state === 'ok'); }"))
        except PlaywrightError:
            return False

    async def auth_text(self, page=None) -> str:
        page = page or self.page
        try:
            return str(await page.evaluate(
                "() => { const e = document.querySelector('#authEntry');"
                " return e ? (e.textContent || '') : ''; }"))
        except PlaywrightError:
            return ""

    async def ui_logout(self, page=None) -> None:
        page = page or self.page
        if not await self.is_logged_in(page):
            return
        await self.go("#/settings", page)
        if await self.has("[data-action='logout']", page):
            with suppress(PlaywrightError):
                await self.click("[data-action='logout']", page)
                await page.wait_for_timeout(450)
        else:
            # 兜底：设置页没渲染出来时按「清 token + 整页重载」处理。
            with suppress(PlaywrightError):
                await page.evaluate("() => localStorage.removeItem('douyin_token')")
                await page.goto(BASE + "/#/feed", wait_until="domcontentloaded",
                                timeout=PAGE_TIMEOUT)
        if page is self.page:
            self.main_user = ""
        else:
            self.peer_user = ""

    async def ui_login(self, account: str, page=None) -> bool:
        page = page or self.page
        if await self.is_logged_in(page):
            text = await self.auth_text(page)
            if NICKNAMES.get(account, account) in text:
                if page is self.page:
                    self.main_user = account
                else:
                    self.peer_user = account
                return True
            await self.ui_logout(page)
        await self.go("#/login", page)
        if not await self.has("#authForm", page):
            return False
        with suppress(PlaywrightError):
            await page.fill("#authAccount", account)
            await page.fill("#authPassword", PASSWORD)
            await page.click("#authSubmit", timeout=3000)
        ok = False
        try:
            await page.wait_for_function(
                "() => { const e = document.querySelector('#authEntry');"
                " return Boolean(e && e.dataset.state === 'ok'); }", timeout=9000)
            ok = True
        except PlaywrightError:
            ok = False
        if ok:
            if page is self.page:
                self.main_user = account
            else:
                self.peer_user = account
        await page.wait_for_timeout(150)
        return ok

    # ---------------- 前置保障 ----------------
    async def ensure_video(self) -> bool:
        current = ""
        with suppress(PlaywrightError):
            current = await self.page.evaluate("() => location.hash || ''")
        if current.startswith("#/video/"):
            return True
        await self.go("#/feed")
        if await self.has(".video-card .cover"):
            with suppress(PlaywrightError):
                await self.page.locator(".video-card .cover").first.click(timeout=3000)
                await self.settle()
                current = await self.page.evaluate("() => location.hash || ''")
                if current.startswith("#/video/"):
                    return True
        if self.video_id:
            await self.go(f"#/video/{self.video_id}")
            current = await self.page.evaluate("() => location.hash || ''")
            return current.startswith("#/video/")
        return False

    def live_stats(self) -> dict:
        """从服务端看直播场次：live 总数 / 不同主播数 / 单主播最多场次。"""
        if not self.api_token:
            return {"live": 0, "hosts": 0, "max_per_host": 0}
        _, data = api("GET", "/api/live/rooms?limit=100", token=self.api_token)
        live = [item for item in data.get("items", [])
                if item.get("status") == "live"]
        hosts: dict[int, int] = {}
        for item in live:
            host = int(item.get("host_id") or 0)
            hosts[host] = hosts.get(host, 0) + 1
        return {"live": len(live), "hosts": len(hosts),
                "max_per_host": max(hosts.values()) if hosts else 0}

    def ensure_live_room(self) -> int:
        """优先复用任一 live 房间；没有就通过 API 以 user01 开一个（仅前置）。"""
        if self.api_token:
            _, data = api("GET", "/api/live/rooms?limit=100", token=self.api_token)
            live = [item for item in data.get("items", []) if item.get("status") == "live"]
            if live:
                return max(int(item.get("id") or 0) for item in live)
            status, data = api("POST", "/api/live/rooms", token=self.api_token,
                               body={"title": LIVE_TITLE})
            if status in (200, 201) and data.get("session"):
                return int(data["session"].get("id") or 0)
        return 0

    async def start_live_ui(self, wait_camera: bool = True) -> int:
        await self.go("#/live")
        if not await self.has("#liveTitle"):
            return 0
        with suppress(PlaywrightError):
            await self.page.fill("#liveTitle", LIVE_TITLE)
            await self.page.click("[data-action='live-start']", timeout=3000)
        try:
            await self.page.wait_for_function(
                "() => /#\\/live\\/\\d+/.test(location.hash)", timeout=7000)
        except PlaywrightError:
            return 0
        room = 0
        with suppress(PlaywrightError):
            match = re.search(r"#/live/(\d+)",
                              await self.page.evaluate("() => location.hash"))
            if match:
                room = int(match.group(1))
        if room:
            self.rooms.append(room)
            if wait_camera:
                await self.page.wait_for_timeout(700)
        return room

    async def submit_report_modal(self, page=None) -> bool:
        page = page or self.page
        try:
            await page.wait_for_selector("#reportModal", timeout=2200)
        except PlaywrightError:
            return False
        radios = page.locator("#reportModal input[name='reason']")
        with suppress(PlaywrightError):
            count = await radios.count()
            if count:
                await radios.nth(self.rng.randrange(count)).check(timeout=1500)
        with suppress(PlaywrightError):
            await page.fill("#reportDetail",
                            self.rng.choice(["", "人类态测试举报", "重复提交" * 20]))
        with suppress(PlaywrightError):
            await page.click("#reportForm button[type='submit']", timeout=2000)
        await page.wait_for_timeout(320)
        return True

    # ---------------- feed ----------------
    async def b_feed_open(self):
        await self.go("#/feed")

    async def b_feed_scroll(self):
        await self.go("#/feed")
        for _ in range(self.rng.randint(2, 6)):
            await self.page.mouse.wheel(0, self.rng.randint(260, 1100))
            await self.page.wait_for_timeout(self.rng.randint(70, 180))
        if self.rng.random() < 0.5:
            with suppress(PlaywrightError):
                await self.page.evaluate(
                    "() => window.scrollTo(0, document.body.scrollHeight)")
                await self.page.wait_for_timeout(self.rng.randint(500, 900))

    async def b_feed_refresh(self):
        await self.go("#/feed")
        for _ in range(self.rng.randint(1, 3)):
            if await self.has("#refreshBtn"):
                with suppress(PlaywrightError):
                    await self.page.click("#refreshBtn", timeout=2000)
            await self.page.wait_for_timeout(self.rng.randint(120, 320))

    async def b_feed_burst_refresh(self):
        """连续刷新 10 次（浏览器 F5 级），模拟用户狂按刷新。"""
        await self.go("#/feed")
        for _ in range(10):
            with suppress(PlaywrightError):
                await self.page.reload(wait_until="commit", timeout=5000)
            await self.page.wait_for_timeout(self.rng.randint(40, 90))
        with suppress(PlaywrightError):
            await self.page.wait_for_load_state("domcontentloaded", timeout=6000)
        await self.settle(self.page, timeout=4000)

    async def feed_tab(self, tab: str):
        await self.go("#/feed")
        selector = f"[data-action='feed-tab'][data-tab='{tab}']"
        if await self.has(selector):
            with suppress(PlaywrightError):
                await self.click(selector)
                await self.settle()

    async def b_feed_tab_following(self):
        await self.feed_tab("following")

    async def b_feed_tab_recommend(self):
        await self.feed_tab("recommend")

    async def b_feed_open_video(self):
        await self.ensure_video()

    async def b_video_back(self):
        if await self.has("[data-action='back']"):
            with suppress(PlaywrightError):
                await self.click("[data-action='back']")
                await self.settle()
        else:
            await self.go("#/feed")

    async def b_video_like(self):
        if not await self.ensure_video():
            return
        if await self.has("[data-action='like']"):
            with suppress(PlaywrightError):
                await self.click("[data-action='like']")
                await self.page.wait_for_timeout(self.rng.randint(200, 450))

    async def b_video_like_double(self):
        """连点两次（实际三连击，含双击手势），测乐观更新/禁用竞态。"""
        if not await self.ensure_video():
            return
        if not await self.has("[data-action='like']"):
            return
        with suppress(PlaywrightError):
            await self.page.locator("[data-action='like']").first.dblclick(
                timeout=2500, delay=self.rng.randint(30, 90))
        await self.page.wait_for_timeout(80)
        with suppress(PlaywrightError):
            await self.page.locator("[data-action='like']").first.click(timeout=1500)

    async def b_video_empty_comment(self):
        if not await self.ensure_video():
            return
        if not await self.has("#commentInput"):
            return
        for text in ("", "   "):
            with suppress(PlaywrightError):
                await self.page.fill("#commentInput", text)
                await self.page.click("#commentForm button[type='submit']",
                                      timeout=2000)
            await self.page.wait_for_timeout(180)

    async def b_video_spam_comment(self):
        if not await self.ensure_video():
            return
        if not await self.has("#commentInput"):
            return
        for _ in range(3):
            content = self.rng.choice([
                "人类态测试评论", "😀🔥🎉", "同一条评论", "长" * 199])
            with suppress(PlaywrightError):
                await self.page.fill("#commentInput", content)
                await self.page.click("#commentForm button[type='submit']",
                                      timeout=2000)
            await self.page.wait_for_timeout(160)

    async def b_video_report(self):
        if not await self.ensure_video():
            return
        selector = "[data-action='report'][data-type='video']"
        if not await self.has(selector):
            return
        with suppress(PlaywrightError):
            await self.click(selector)
            await self.submit_report_modal()

    async def b_video_report_abandon(self):
        """打开举报弹窗后按浏览器「后退」，验证弹窗是否随路由切换关闭。"""
        if not await self.ensure_video():
            return
        selector = "[data-action='report'][data-type='video']"
        if not await self.has(selector):
            return
        with suppress(PlaywrightError):
            await self.click(selector)
            await self.page.wait_for_selector("#reportModal", timeout=2200)
        if not await self.has("#reportModal"):
            return
        with suppress(PlaywrightError):
            await self.page.go_back(wait_until="domcontentloaded", timeout=4000)
        await self.settle()
        if await self.has("#reportModal"):
            self.sink.record(
                "state", "离开页面后举报弹窗仍覆盖新页面（需 Esc/取消才能关）",
                "state", url=self.page.url)
            with suppress(PlaywrightError):
                await self.page.keyboard.press("Escape")

    async def b_deep_link_bad(self):
        """打开过期的视频/直播/用户深链，测 404 页面是否白屏。"""
        for path in ("#/video/999999", "#/live/999999", "#/profile/999999"):
            await self.go(path)
            await self.page.wait_for_timeout(180)

    # ---------------- 直播（主播侧） ----------------
    async def b_live_list(self):
        await self.go("#/live")

    async def b_live_start_same(self):
        await self.start_live_ui()

    async def b_live_start_exit(self):
        """开播成功后立刻跳出直播间。

        2026-12-03 需求变更：只有主播点「结束直播」或 100 分钟无动静才结束；
        刷新/关页/离开路由都**不允许**结束直播。因此这里断言的是相反方向：
        离开后房间应保持 live，若被自动 ended 才是缺陷（误杀正在进行的直播）。
        """
        room = await self.start_live_ui(wait_camera=False)
        if room:
            await self.go("#/feed")
            await asyncio.sleep(0.6)
            status, data = api("GET", f"/api/live/{room}", token=self.api_token)
            if status == 200 and data.get("status") == "ended":
                self.sink.record(
                    "state", "主播离开直播间后房间被自动结束（100 分钟内不应结束）",
                    "state", url=f"#/live/{room}")

    async def b_live_start_three(self):
        """连开 3 个播（同名），中间不结束。"""
        for index in range(3):
            room = await self.start_live_ui(wait_camera=False)
            if not room:
                break
            if index < 2:
                await self.go("#/live")
        stats = self.live_stats()
        if stats["max_per_host"] >= 3:
            self.sink.record(
                "state", f"同一主播可同时保留 {stats['max_per_host']} 个 live 场次"
                         "（开始直播无单场约束）", "state", url=self.page.url)

    async def b_live_start_double_click(self):
        """双击「开始直播」：验证前端是否防重复提交。"""
        await self.go("#/live")
        if not await self.has("#liveTitle"):
            return
        before = self.live_stats()["live"]
        with suppress(PlaywrightError):
            await self.page.fill("#liveTitle", LIVE_TITLE)
            await self.page.evaluate(
                "() => { const b = document.querySelector(\"[data-action='live-start']\");"
                " if (b) { b.click(); b.click(); } }")
        await self.page.wait_for_timeout(1500)
        after = self.live_stats()["live"]
        delta = after - before
        if delta >= 2:
            self.sink.record(
                "state", f"双击「开始直播」一次创建了 {delta} 个直播场次（无防重）",
                "state", url=self.page.url)

    async def b_live_end_current(self):
        if not await self.has("[data-action='live-end']"):
            room = self.rooms[-1] if self.rooms else self.ensure_live_room()
            if room:
                await self.go(f"#/live/{room}")
        if await self.has("[data-action='live-end']"):
            with suppress(PlaywrightError):
                await self.click("[data-action='live-end']")
                await self.page.wait_for_timeout(1100)

    async def b_live_enter_first(self):
        await self.go("#/live")
        cards = self.page.locator(".live-card")
        if await cards.count():
            with suppress(PlaywrightError):
                await cards.first.click(timeout=3000)
                await self.settle()

    async def b_live_camera_click(self):
        """进自己的直播间乱点摄像头/屏幕共享（无权限环境应快速失败并提示）。"""
        room = self.ensure_live_room()
        if not room:
            return
        await self.go(f"#/live/{room}")
        for selector in ("#liveCameraBtn", "#liveScreenBtn"):
            if await self.has(selector):
                with suppress(PlaywrightError):
                    await self.click(selector, timeout=2500)
                    await self.page.wait_for_timeout(650)

    # ---------------- 直播（观众侧，peer 页面） ----------------
    async def b_viewer_enter(self):
        room = self.ensure_live_room()
        if room:
            await self.go(f"#/live/{room}", self.peer)

    async def b_live_spam_20(self):
        """进别人直播间狂发 20 条弹幕（空/超长/表情/重复）。"""
        room = self.ensure_live_room()
        if not room:
            return
        await self.go(f"#/live/{room}", self.peer)
        if not await self.has("#liveInput", self.peer):
            return
        try:
            enabled = await self.peer.locator("#liveInput").first.is_enabled()
        except PlaywrightError:
            enabled = False
        if not enabled:
            # 游客态：输入框禁用，连点发送按钮验证前端拦截是否稳定。
            for _ in range(3):
                with suppress(PlaywrightError):
                    await self.peer.locator("[data-action='live-send']").first.click(
                        timeout=1000)
            return
        for index in range(20):
            mode = index % 7
            try:
                if mode == 0:
                    await self.peer.fill("#liveInput", "")
                elif mode == 1:
                    await self.peer.fill("#liveInput", "😀🔥🎉" * self.rng.randint(3, 8))
                elif mode == 2:
                    await self.peer.fill("#liveInput", "长" * 200)
                elif mode == 3:
                    await self.peer.evaluate(
                        "(value) => { const input = document.querySelector('#liveInput');"
                        " if (input) input.value = value; }", "长" * 260)
                elif mode == 4:
                    await self.peer.fill("#liveInput", "   ")
                else:
                    await self.peer.fill("#liveInput", self.rng.choice([
                        "人类态弹幕", "连发测试", "123", "同一个名字"]))
            except PlaywrightError:
                pass
            try:
                if index % 3 == 0:
                    await self.peer.locator("#liveInput").first.press(
                        "Enter", timeout=1500)
                else:
                    await self.peer.locator("[data-action='live-send']").first.click(
                        timeout=1500)
            except PlaywrightError:
                pass
            await self.peer.wait_for_timeout(self.rng.randint(70, 140))
        await self.peer.wait_for_timeout(500)

    async def b_live_report_danmaku(self):
        room = self.ensure_live_room()
        if not room:
            return
        await self.go(f"#/live/{room}", self.peer)
        reports = self.peer.locator("button.live-msg-report")
        if await reports.count():
            with suppress(PlaywrightError):
                await reports.first.click(timeout=2500)
                await self.submit_report_modal(self.peer)

    async def b_live_report_session(self):
        room = self.ensure_live_room()
        if not room:
            return
        await self.go(f"#/live/{room}", self.peer)
        if await self.has("button.live-report-btn", self.peer):
            with suppress(PlaywrightError):
                await self.click("button.live-report-btn", self.peer)
                await self.submit_report_modal(self.peer)

    async def b_live_reenter(self):
        room = self.ensure_live_room()
        if not room:
            return
        await self.go(f"#/live/{room}", self.peer)
        await self.go("#/feed", self.peer)
        await self.go(f"#/live/{room}", self.peer)

    async def b_viewer_guest(self):
        """观众退出登录后再进直播间（游客看播）。"""
        with suppress(PlaywrightError):
            await self.peer.evaluate("() => localStorage.removeItem('douyin_token')")
            await self.peer.goto(BASE + "/#/feed", wait_until="domcontentloaded",
                                 timeout=PAGE_TIMEOUT)
        self.peer_user = ""
        room = self.ensure_live_room()
        if room:
            await self.go(f"#/live/{room}", self.peer)

    async def b_live_viewers_abandon(self):
        room = self.ensure_live_room()
        if not room:
            return
        await self.go(f"#/live/{room}", self.peer)
        if not await self.has("[data-action='live-viewers-all']", self.peer):
            return
        with suppress(PlaywrightError):
            await self.click("[data-action='live-viewers-all']", self.peer)
            await self.peer.wait_for_selector("#liveViewersModal", timeout=2500)
        if not await self.has("#liveViewersModal", self.peer):
            return
        with suppress(PlaywrightError):
            await self.peer.evaluate("() => { location.hash = '#/feed'; }")
            await self.peer.wait_for_timeout(650)
        if await self.has("#liveViewersModal", self.peer):
            self.sink.record(
                "state", "离开直播间后「在线观众」弹窗仍覆盖新页面", "state",
                label="peer", url=self.peer.url)
            with suppress(PlaywrightError):
                await self.peer.keyboard.press("Escape")

    async def b_peer_login(self):
        await self.ui_login("user02", self.peer)

    # ---------------- 账号 / 社交 ----------------
    async def b_login_user01(self):
        await self.ui_login("user01")

    async def b_login_user02(self):
        await self.ui_login("user02")

    async def b_logout(self):
        await self.ui_logout()

    async def b_account_switch(self):
        await self.ui_logout()
        self.switch_seq += 1
        target = "user02" if self.switch_seq % 2 == 1 else "user01"
        await self.ui_login(target)

    async def b_messages(self):
        if not await self.is_logged_in():
            await self.ui_login("user02")
        await self.go("#/messages")
        if await self.has("[data-action='msg-tab'][data-tab='dm']"):
            with suppress(PlaywrightError):
                await self.click("[data-action='msg-tab'][data-tab='dm']")
                await self.page.wait_for_timeout(350)
        await self.go("#/messages?dm=1")
        if not await self.has("#dmForm"):
            return
        for index in range(3):
            text = self.rng.choice([
                "你好", "人类态私信😀", "长" * 500, "   ", "重复私信"])
            with suppress(PlaywrightError):
                if text.strip():
                    await self.page.fill("#dmInput", text)
                await self.page.locator("#dmInput").first.press("Enter", timeout=1500)
            await self.page.wait_for_timeout(220)
        if self.rng.random() < 0.5:
            await self.go("#/messages")

    async def b_search(self):
        await self.go("#/search")
        query = self.rng.choice([
            "猫", "美食", "旅行", "live", "😀", "#美食",
            "<script>alert(1)</script>", "a" * 80, "测试 空格", ""])
        if query:
            with suppress(PlaywrightError):
                await self.page.fill("#searchInput", query)
                await self.page.click("[data-action='search-submit']", timeout=2500)
                await self.page.wait_for_timeout(450)
        for search_type in self.rng.sample(("video", "user", "tag"),
                                           self.rng.randint(1, 2)):
            selector = f"[data-action='search-type'][data-type='{search_type}']"
            if await self.has(selector):
                with suppress(PlaywrightError):
                    await self.click(selector)
                    await self.page.wait_for_timeout(320)
        if self.rng.random() < 0.3 and await self.has("[data-action='search-clear']"):
            with suppress(PlaywrightError):
                await self.click("[data-action='search-clear']")

    async def b_publish(self):
        if not await self.is_logged_in():
            await self.ui_login("user01")
        await self.go("#/publish")
        with suppress(PlaywrightError):
            await self.page.fill("#titleInput", self.rng.choice(
                ["", "a", "长" * 100, "人类态发布测试"]))
            await self.page.fill("#descInput", "破坏性输入😀" * 10)
        boxes = self.page.locator("#tagPicker input[type='checkbox']")
        with suppress(PlaywrightError):
            count = await boxes.count()
            for index in range(min(count, 6)):
                with suppress(PlaywrightError):
                    await boxes.nth(index).check(timeout=1200)
                await self.page.wait_for_timeout(40)
        # 按钮多为 disabled；用 DOM click 模拟「明知不可为而点之」。
        with suppress(PlaywrightError):
            await self.page.evaluate(
                "() => { const b = document.querySelector('#publishSubmit');"
                " if (b) b.click(); const f = document.querySelector('#publishToFeed');"
                " if (f) f.click(); }")
        await self.page.wait_for_timeout(250)
        if await self.has("[data-action='reset-publish']"):
            with suppress(PlaywrightError):
                await self.click("[data-action='reset-publish']")

    async def b_profile(self):
        await self.go("#/profile")
        tabs = self.rng.sample(("works", "likes", "favorites"),
                               self.rng.randint(1, 3))
        for tab in tabs:
            selector = f"[data-action='profile-tab'][data-tab='{tab}']"
            if await self.has(selector):
                with suppress(PlaywrightError):
                    await self.click(selector)
                    await self.page.wait_for_timeout(320)

    async def b_settings(self):
        await self.go("#/settings")
        for theme in ("dark", "light"):
            selector = f"[data-action='theme'][data-theme='{theme}']"
            if await self.has(selector):
                with suppress(PlaywrightError):
                    await self.click(selector)
                    await self.page.wait_for_timeout(140)
        if await self.has("[data-action='save-privacy']"):
            with suppress(PlaywrightError):
                await self.click("[data-action='save-privacy']")
                await self.page.wait_for_timeout(240)

    async def b_wait(self):
        await self.page.wait_for_timeout(self.rng.randint(200, 800))
        if self.rng.random() < 0.5:
            await self.peer.wait_for_timeout(self.rng.randint(200, 800))

    # ---------------- 单动作执行 ----------------
    async def run_action(self, name: str) -> None:
        self.sink.begin(name, self.actions_done + 1)
        self.actions_done += 1
        self.action_counts[name] += 1
        try:
            await asyncio.wait_for(getattr(self, "b_" + name)(), timeout=ACTION_TIMEOUT)
        except asyncio.TimeoutError:
            self.sink.record("timeout", f"行为超时 {name}", "soft")
        except PlaywrightError as exc:
            self.sink.record("action", f"{name}: {type(exc).__name__}: {exc}", "soft")
        except Exception as exc:  # noqa: BLE001 - 行为内部异常不应中断整轮
            self.sink.record("action", f"{name}: {type(exc).__name__}: {exc}", "soft")
        finally:
            await self.probe_all()
            self.sink.end()
        await self.capture_pending()
        with suppress(PlaywrightError):
            await self.page.wait_for_timeout(self.rng.randint(15, 60))

    # ---------------- 单轮 ----------------
    async def new_contexts(self) -> None:
        self.ctx_main = await self.browser.new_context(
            viewport={"width": 1280, "height": 900},
            locale="zh-CN", timezone_id="Asia/Shanghai",
            extra_http_headers={"X-Forwarded-For":
                                f"10.88.{self.round_no % 200}.11"})
        self.ctx_peer = await self.browser.new_context(
            viewport={"width": 390, "height": 844}, is_mobile=True,
            has_touch=True, locale="zh-CN", timezone_id="Asia/Shanghai",
            extra_http_headers={"X-Forwarded-For":
                                f"10.88.{self.round_no % 200}.22"})
        for context in (self.ctx_main, self.ctx_peer):
            await context.add_init_script(INIT_SCRIPT)
        self.page = await self.ctx_main.new_page()
        self.peer = await self.ctx_peer.new_page()
        self.page.set_default_timeout(5000)
        self.peer.set_default_timeout(5000)
        self.attach(self.page, "main")
        self.attach(self.peer, "peer")

    async def capture_state_evidence(self) -> None:
        """状态类缺陷（幽灵/重复直播）统一拍一张直播列表全页图作证据。"""
        groups = [group for group in self.sink.state_groups() if not group["shot"]]
        if not groups or self.page is None or self.page.is_closed():
            return
        with suppress(PlaywrightError):
            await self.go("#/live")
            await self.page.wait_for_timeout(500)
        for group in groups:
            index = list(self.sink.groups).index(
                next(key for key, value in self.sink.groups.items()
                     if value is group)) + 1
            path = SHOTS / f"r{group['round']}-state{index}.png"
            with suppress(PlaywrightError):
                await self.page.screenshot(path=str(path), full_page=True,
                                           timeout=5000)
                group["shot"] = str(path)

    async def close_contexts(self) -> None:
        self.sink.behavior = ""
        for context in (self.ctx_main, self.ctx_peer):
            if context is not None:
                with suppress(PlaywrightError):
                    await context.close()
        self.ctx_main = self.ctx_peer = None
        self.page = self.peer = None

    async def run_round(self, round_no: int) -> dict:
        self.round_no = round_no
        self.sink.round = round_no
        self.sink.round_hard = 0
        self.sink.round_soft = 0
        self.sink.round_state = 0
        self.actions_done = 0
        self.rooms = []
        self.main_user = ""
        self.peer_user = ""
        started = time.monotonic()
        await self.new_contexts()
        try:
            for name in PREFIX:
                if self.actions_done >= self.args.actions:
                    break
                await self.run_action(name)
            while self.actions_done < self.args.actions:
                await self.run_action(self.weighted_choice())
        finally:
            await self.capture_state_evidence()
            await self.close_contexts()
        elapsed = time.monotonic() - started
        self.round_elapsed = elapsed
        row = {
            "round": round_no,
            "actions": self.actions_done,
            "errors": self.sink.round_hard,
            "http4xx": self.sink.round_soft,
            "state": self.sink.round_state,
            "elapsed_s": round(elapsed, 1),
        }
        print(f"round={round_no} actions={self.actions_done} "
              f"errors={self.sink.round_hard} http4xx={self.sink.round_soft} "
              f"state={self.sink.round_state} elapsed={elapsed:.1f}s", flush=True)
        return row

    def weighted_choice(self) -> str:
        names = list(WEIGHTS)
        weights = [WEIGHTS[name] for name in names]
        return self.rng.choices(names, weights=weights, k=1)[0]

    async def run(self) -> int:
        rows = []
        started = time.monotonic()
        for round_no in range(1, self.args.rounds + 1):
            rows.append(await self.run_round(round_no))
            if self.args.max_seconds and time.monotonic() - started > self.args.max_seconds:
                print(f"[h1] 达到 --max-seconds={self.args.max_seconds}，"
                      f"在第 {round_no} 轮后停止（未跑满 {self.args.rounds} 轮）",
                      flush=True)
                break
        self.print_summary(rows)
        return 0 if not self.sink.hard_groups() else 1

    def print_summary(self, rows: list[dict]) -> None:
        print("=" * 78, flush=True)
        print(f"轮次统计: rounds={len(rows)} "
              f"actions={sum(row['actions'] for row in rows)} "
              f"hard_events={self.sink.total_hard} "
              f"state_events={self.sink.total_state} "
              f"soft_events={self.sink.total_soft}", flush=True)
        for row in rows:
            print(f"  round={row['round']} actions={row['actions']} "
                  f"errors={row['errors']} http4xx={row['http4xx']} "
                  f"state={row['state']} elapsed={row['elapsed_s']}s", flush=True)
        hard = self.sink.hard_groups()
        state = self.sink.state_groups()
        soft = self.sink.soft_groups()
        print("-" * 78, flush=True)
        print(f"去重异常清单（硬异常 {len(hard)} 组 / 软异常 {len(soft)} 组）", flush=True)
        for index, group in enumerate(hard, 1):
            print(f"[H{index}] {group['kind']} count={group['count']} "
                  f"rounds={sorted(group['rounds'])}", flush=True)
            print(f"     现象: {group['detail']}", flush=True)
            print(f"     触发行为: {group['behavior']} | 前3: "
                  f"{' -> '.join(group['prev']) or '（无）'}", flush=True)
            print(f"     页面: {group['label']} | URL: {group['url']}", flush=True)
            print(f"     截图: {group['shot'] or '（未截到）'}", flush=True)
        if state:
            print("-" * 78, flush=True)
            print(f"状态类缺陷（自定义断言 {len(state)} 组）:", flush=True)
            for index, group in enumerate(state, 1):
                print(f"[S{index}] {group['detail']} count={group['count']} "
                      f"rounds={sorted(group['rounds'])}", flush=True)
                print(f"     触发行为: {group['behavior']} | 前3: "
                      f"{' -> '.join(group['prev']) or '（无）'}", flush=True)
                print(f"     截图: {group['shot'] or '（未截到）'}", flush=True)
        if soft:
            print("-" * 78, flush=True)
            print("软异常（预期内 4xx / 选择器超时等，供人工复核）:", flush=True)
            for index, group in enumerate(soft[:40], 1):
                print(f"[S{index}] {group['kind']} count={group['count']} "
                      f"rounds={sorted(group['rounds'])} :: {group['detail'][:220]} "
                      f"| 行为={group['behavior']}", flush=True)
            if len(soft) > 40:
                print(f"... 其余 {len(soft) - 40} 组见 summary.json", flush=True)
        print(f"runtime_failures={len(hard)} state_issues={len(state)} "
              f"FAILURES={len(hard) + len(state)}", flush=True)
        print("行为覆盖: " + ", ".join(
            f"{name}={count}" for name, count in
            sorted(self.action_counts.items())), flush=True)

        payload = {
            "head": self.args.head,
            "app_sha256": self.args.app_sha,
            "binary": self.args.binary,
            "port": PORT,
            "started_at": self.args.started_at,
            "env": {"DOUYIN_RATE_LIMIT": "0", "camera": "denied"},
            "rounds": rows,
            "db_before": self.args.db_before,
            "db_after": db_counts(WORK / "douyin.db"),
            "action_counts": dict(sorted(self.action_counts.items())),
            "state_groups": [
                {**{key: value for key, value in group.items()
                    if key not in ("rounds", "shot")},
                 "rounds": sorted(group["rounds"]), "shot": group["shot"]}
                for group in state],
            "hard_groups": [
                {**{key: value for key, value in group.items()
                    if key not in ("rounds", "shot")},
                 "rounds": sorted(group["rounds"]), "shot": group["shot"]}
                for group in hard],
            "soft_groups": [
                {**{key: value for key, value in group.items()
                    if key not in ("rounds", "shot")},
                 "rounds": sorted(group["rounds"]), "shot": group["shot"]}
                for group in soft],
        }
        with suppress(OSError):
            (WORK / "summary.json").write_text(
                json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")
            print(f"明细: {WORK / 'summary.json'}", flush=True)


# 每轮固定前缀：保证 10 轮里每类行为都被执行，而不是全靠随机。
PREFIX = [
    "login_user01",          # 账号：登录
    "feed_open",
    "feed_scroll",
    "feed_open_video",       # feed：进详情
    "video_like",            # 点赞
    "video_like_double",     # 连点两次点赞
    "video_empty_comment",   # 评论空提交
    "video_spam_comment",    # 连续评论
    "video_report",
    "video_report_abandon",  # 弹窗不关直接后退
    "video_back",            # 返回
    "feed_tab_following",    # 切「关注」
    "feed_tab_recommend",    # 切「推荐」
    "feed_burst_refresh",    # 连续刷新 10 次
    "live_list",
    "live_start_same",       # 自己开播（固定同名）
    "live_end_current",      # 结束直播
    "live_start_same",       # 再开同名
    "live_start_three",      # 连开 3 个播
    "live_start_double_click",  # 双击开播
    "live_start_exit",       # 开播后立刻退出
    "peer_login",            # user02 进别人直播间
    "viewer_enter",
    "live_spam_20",          # 狂发 20 条弹幕
    "live_report_danmaku",   # 举报弹幕
    "live_report_session",   # 举报直播
    "live_reenter",          # 退出再进
    "live_viewers_abandon",  # 观众弹窗残留
    "live_end_current",      # 主播结束，观众在场
    "viewer_enter",          # 观众再进（已结束房间）
    "account_switch",        # 切账号
    "messages",              # 私信
    "search",                # 搜索乱搜
    "publish",               # 发布页乱点
    "profile",
    "settings",
    "logout",                # 登出
    "feed_open",             # 游客刷 feed
]

# 随机阶段权重：高频真实动作权重更高。
WEIGHTS = {
    "feed_open": 2,
    "feed_scroll": 4,
    "feed_refresh": 3,
    "feed_burst_refresh": 1,
    "feed_tab_following": 1,
    "feed_tab_recommend": 2,
    "feed_open_video": 3,
    "video_like": 1,
    "video_like_double": 2,
    "video_empty_comment": 2,
    "video_spam_comment": 1,
    "video_report": 1,
    "video_report_abandon": 1,
    "video_back": 1,
    "deep_link_bad": 1,
    "live_list": 2,
    "live_start_same": 2,
    "live_start_exit": 1,
    "live_start_three": 1,
    "live_start_double_click": 1,
    "live_end_current": 2,
    "live_enter_first": 2,
    "live_camera_click": 1,
    "viewer_enter": 3,
    "live_spam_20": 2,
    "live_report_danmaku": 2,
    "live_report_session": 1,
    "live_reenter": 2,
    "live_viewers_abandon": 1,
    "viewer_guest": 1,
    "peer_login": 2,
    "login_user01": 1,
    "login_user02": 1,
    "account_switch": 1,
    "logout": 1,
    "messages": 2,
    "search": 3,
    "publish": 2,
    "profile": 2,
    "settings": 1,
    "wait": 2,
}


# ---------------------------------------------------------------------------
# 入口
# ---------------------------------------------------------------------------
def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description="抖音人类态模糊测试器（H1）")
    parser.add_argument("--rounds", type=int, default=10, help="轮数（默认 10）")
    parser.add_argument("--actions", type=int, default=100,
                        help="每轮行为数，含固定前缀（默认 100）")
    parser.add_argument("--seed", type=int, default=20261203, help="随机种子")
    parser.add_argument("--max-seconds", type=int, default=0,
                        help="总时限（秒），0 表示不限")
    return parser.parse_args()


async def async_main(args) -> int:
    binary_src = resolve_binary()
    binary = prepare(binary_src)
    args.binary = str(binary_src)
    args.head = git_head()
    args.app_sha = sha256_file(STATIC_SRC / "app.js")
    args.started_at = time.strftime("%Y-%m-%dT%H:%M:%S%z")
    args.db_before = db_counts(WORK / "douyin.db")
    print(f"[h1] HEAD={args.head} app.js={args.app_sha} "
          f"binary={Path(args.binary).name} port={PORT}", flush=True)
    print(f"[h1] work={WORK} db_before={args.db_before}", flush=True)

    proc = start_service(binary)
    try:
        token = login_api("user01", "10.88.0.1")
        ended = cleanup_live_rooms(token)
        print(f"[h1] 启动清理：结束遗留 live 房间 {ended} 个", flush=True)

        sink = Sink()
        rng = random.Random(args.seed)
        async with async_playwright() as playwright:
            browser = await playwright.chromium.launch(
                headless=True,
                args=[
                    "--no-sandbox",
                    "--disable-dev-shm-usage",
                    "--disable-gpu",
                    "--mute-audio",
                    "--hide-scrollbars",
                    "--autoplay-policy=no-user-gesture-required",
                    "--disable-background-timer-throttling",
                    "--disable-renderer-backgrounding",
                    "--disable-backgrounding-occluded-windows",
                ])
            try:
                fuzz = Fuzz(browser, sink, rng, args)
                fuzz.api_token = token
                counts = db_counts(WORK / "douyin.db")
                _, video_data = api("GET", "/api/videos?limit=1", token=token)
                items = video_data.get("items") or []
                fuzz.video_id = int(items[0]["id"]) if items else 0
                print(f"[h1] 起始视频数={counts.get('videos')} "
                      f"备用 video_id={fuzz.video_id}", flush=True)
                code = await fuzz.run()
                print(f"[h1] 轮末直播场次: {fuzz.live_stats()}", flush=True)
            finally:
                with suppress(PlaywrightError):
                    await browser.close()
    finally:
        stop_service(proc)
        time.sleep(0.3)
        print(f"[h1] 服务已停止 port_free={not port_open()}", flush=True)
        print(f"[h1] db_after={db_counts(WORK / 'douyin.db')}", flush=True)
    return code


def main() -> int:
    args = parse_args()
    if args.rounds < 1 or args.actions < 1:
        print("[h1] --rounds/--actions 必须 >= 1", file=sys.stderr)
        return 2
    try:
        return asyncio.run(async_main(args))
    except SystemExit as exc:
        print(str(exc), file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        print("[h1] 用户中断", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
