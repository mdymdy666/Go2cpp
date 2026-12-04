#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H50 抖音「bug 修复线」缺陷复现（合集可见性泄露 / 封禁后旧 token 仍可写）。

这两个缺陷是**产品代码**问题（server/handlers.cpp、store/dao.cpp），按 B 线
约定本脚本只复现、不改产品代码；断言写成「修复后应满足的正确行为」，
因此：

  - 当前 HEAD（未修）：脚本输出 failures>0、退出码 1，即「修前失败」证据；
  - A 线按报告建议修复后再跑：checks=N failures=0、退出码 0，即「修后通过」。

缺陷 1（P1，越权泄露）：GET /api/collections/:id 与 /api/collections?user_id=
  只按 v.status='published' 过滤（store/dao.cpp:2127 ListCollectionVideos、
  store/dao.cpp:1904 kCollectionSelect），没有：
    - v.visibility 过滤（私密 private / 仅粉丝 followers 仍出现在合集里）；
    - v.taken_down = 0 过滤（管理员下架的视频仍在合集里）。
  于是私密/下架视频的标题、封面、播放路径对他人和游客仍可见，而
  GET /api/videos/:id 已 404。合集列表的 video_count 也把私密/下架视频算进去。

缺陷 2（P1，封禁失效）：AuthService::Authenticate（server/auth.cpp:140）只验
  签名/过期/epoch，不查 users.status；ban 接口（server/handlers.cpp:4087）
  也没有 RevokeUserTokens。封禁后旧 token 仍可点赞/评论/建合集，直到 24h
  过期或重启（重启后 token epoch 归零，旧 token 反而复活）。

隔离（同 fuzz_user.py）：端口 30196（H50_PORT 可覆盖）、工作目录
/var/tmp/douyin-h50f、SQLite backup API 快照、media 硬链接、静态文件快照；
只按 pid 文件停止自己启动的进程，不 pkill -x，不写 30080。

用法：
  python3 user/modules/app/douyin/scripts/verify_h50_findings.py
  H50_BIN=.build-h48/user/modules/app/douyin/douyin python3 .../verify_h50_findings.py
输出：checks=N failures=M；退出码 0=全部符合正确行为（缺陷已修）、
      1=存在缺陷、2=环境失败。
"""
from __future__ import annotations

import contextlib
import json
import os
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

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]          # user/modules/app/douyin
REPO = ROOT.parents[3]                             # 仓库根
WORK = Path(os.environ.get("H50_WORK", "/var/tmp/douyin-h50f"))
PORT = int(os.environ.get("H50_PORT", "30196"))
BASE = os.environ.get("H50_BASE", f"http://127.0.0.1:{PORT}").rstrip("/")
PASSWORD = "Passw0rd!"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_SRC = ROOT / "static"
SCHEMA_SRC = ROOT / "store/schema.sql"

ROWS: list[tuple[str, bool, str, str]] = []
LAST_UTF8_OK = True


def _decode_body(raw_bytes: bytes) -> str:
    """解码响应体，并记录响应体是否为合法 UTF-8（判定服务端是否吐出 CESU-8）。"""
    global LAST_UTF8_OK
    try:
        text = raw_bytes.decode("utf-8")
        LAST_UTF8_OK = True
        return text
    except UnicodeDecodeError:
        LAST_UTF8_OK = False
        return raw_bytes.decode("utf-8", errors="replace")


def check(name: str, ok: bool, expected: str, actual: str) -> None:
    ROWS.append((name, bool(ok), expected, actual))
    print(("[PASS] " if ok else "[FAIL] ") + name, flush=True)
    if not ok:
        print(f"       期望: {expected}\n       实际: {actual}", flush=True)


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
            raw = _decode_body(resp.read())
            try:
                return resp.status, json.loads(raw or "null")
            except json.JSONDecodeError:
                return resp.status, {"raw": raw}
    except urllib.error.HTTPError as exc:
        raw = _decode_body(exc.read())
        try:
            return exc.code, json.loads(raw or "null")
        except json.JSONDecodeError:
            return exc.code, {"raw": raw}


def login(username: str) -> tuple[str, dict]:
    status, data = api("POST", "/api/auth/login",
                       body={"account": username, "password": PASSWORD})
    if status != 200 or not isinstance(data, dict) or not data.get("token"):
        raise SystemExit(f"[h50] 登录 {username} 失败: {status} {data}")
    return data["token"], data["user"]


def port_open() -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.4)
        return sock.connect_ex(("127.0.0.1", PORT)) == 0


def health() -> bool:
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=1.5) as resp:
            return resp.status == 200
    except Exception:
        return False


def resolve_binary() -> Path:
    env = os.environ.get("H50_BIN")
    if env:
        path = Path(env)
        if not path.is_file():
            raise SystemExit(f"[h50] H50_BIN 不存在: {path}")
        return path
    candidates = [p for p in REPO.glob(".build-*/user/modules/app/douyin/douyin")
                  if p.is_file() and not p.as_posix().count("asan")
                  and not p.as_posix().count("tsan")]
    if not candidates:
        raise SystemExit("[h50] 找不到 douyin 二进制；请设置 H50_BIN")
    candidates.sort(key=lambda p: p.stat().st_mtime, reverse=True)
    return candidates[0]


def prepare(binary_src: Path) -> Path:
    if not DB_SRC.is_file():
        raise SystemExit(f"[h50] 找不到 DB: {DB_SRC}")
    WORK.mkdir(parents=True, exist_ok=True)
    for child in WORK.iterdir():
        if child.is_symlink() or child.is_file():
            child.unlink(missing_ok=True)
        else:
            shutil.rmtree(child, ignore_errors=True)

    src = sqlite3.connect(f"file:{DB_SRC}?mode=ro", uri=True, timeout=30)
    dst = sqlite3.connect(str(WORK / "douyin.db"), timeout=30)
    try:
        src.backup(dst)
    finally:
        dst.close()
        src.close()

    media = WORK / "media"
    media.mkdir()

    def link_tree(source: Path, target: Path) -> None:
        target.mkdir(parents=True, exist_ok=True)
        for entry in source.iterdir():
            dest = target / entry.name
            if entry.is_dir():
                link_tree(entry, dest)
            elif entry.is_file():
                with contextlib.suppress(OSError):
                    os.link(entry, dest)

    if MEDIA_SRC.is_dir():
        for entry in MEDIA_SRC.iterdir():
            if entry.name == "replays":
                continue
            if entry.is_dir():
                link_tree(entry, media / entry.name)
    (media / "replays").mkdir(exist_ok=True)

    static_dir = WORK / "static"
    shutil.copytree(STATIC_SRC, static_dir)
    shutil.copy2(SCHEMA_SRC, WORK / "schema.sql")
    (WORK / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {PORT}\n"
        f"data_dir = {WORK}\n"
        f"schema_path = {WORK / 'schema.sql'}\n"
        f"static_dir = {static_dir}\n"
        "workers = 8\n", encoding="utf-8")
    binary = WORK / "douyin-h50f"
    shutil.copy2(binary_src, binary)
    binary.chmod(0o755)
    return binary


def start_service(binary: Path):
    if port_open():
        raise SystemExit(f"[h50] 端口 {PORT} 已被占用，拒绝复用（不 pkill）")
    log_path = WORK / "server.log"
    log = log_path.open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), env=dict(os.environ, DOUYIN_ADMIN_USERS="user01",
                                DOUYIN_RATE_LIMIT="0"),
        stdout=log, stderr=subprocess.STDOUT, start_new_session=True)
    log.close()
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(100):
        if proc.poll() is not None:
            raise SystemExit(f"[h50] 服务启动失败，见 {log_path}")
        if health():
            return proc
        time.sleep(0.2)
    stop_service(proc)
    raise SystemExit(f"[h50] 服务 20s 内未就绪，见 {log_path}")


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


def collection_detail(cid: int, token: str | None = None):
    return api("GET", f"/api/collections/{cid}", token=token)


def video_ids(payload) -> list[int]:
    videos = (payload or {}).get("videos") or []
    return [int(item.get("id") or 0) for item in videos]


def list_collections(uid: int, token: str | None = None):
    return api("GET", f"/api/collections?user_id={uid}", token=token)


# ---------------------------------------------------------------------------
# 缺陷 1：合集泄露私密/仅粉丝/已下架视频
# ---------------------------------------------------------------------------
def reproduce_collection_visibility(t4: str, uid4: int, t2: str, uid2: int,
                                    t1: str) -> int:
    status, payload = api("GET", "/api/feed?limit=100")
    items = [item for item in (payload or {}).get("items") or []
             if int(item.get("author_id") or 0) == uid4
             and str(item.get("status") or "") == "published"]
    if status != 200 or not items:
        raise SystemExit(f"[h50] feed 里没有 user04 的已发布视频: {status}")
    vid = int(items[0]["id"])
    title = str(items[0].get("title") or "")

    status, payload = api("POST", "/api/collections", token=t4,
                          body={"title": "H50 可见性复现",
                                "description": "verify_h50_findings"})
    cid = int(((payload or {}).get("collection") or {}).get("id") or 0)
    if status != 201 or cid <= 0:
        raise SystemExit(f"[h50] 建合集失败: {status} {payload}")
    added = api("POST", f"/api/collections/{cid}/videos", token=t4,
                body={"video_id": vid})[0]
    print(f"[h50] 缺陷1 现场: cid={cid} vid={vid} 《{title}》 added={added}",
          flush=True)

    # 对照：公开状态下他人/游客都能在合集里看到，且 count 自洽。
    guest = collection_detail(cid)
    other = collection_detail(cid, t2)
    g_ids = video_ids(guest[1])
    check("公开视频在他人合集详情可见（对照）", vid in g_ids,
          "公开视频出现在合集 videos 中", f"ids={g_ids}")
    check("公开视频在游客合集详情可见（对照）", vid in video_ids(other[1]),
          "公开视频出现在游客合集 videos 中", f"ids={video_ids(other[1])}")
    listing = list_collections(uid4)
    row = next((c for c in (listing[1] or {}).get("items") or []
                if int(c.get("id") or 0) == cid), {})
    check("公开状态合集 video_count=1（对照）",
          int(row.get("video_count") or -1) == 1,
          "video_count=1", f"video_count={row.get('video_count')}")

    # 缺陷 1a：作者把视频设为私密后，合集详情仍对他人/游客返回该视频。
    vis = api("PUT", f"/api/videos/{vid}/visibility", token=t4,
              body={"visibility": "private"})
    check("作者可把视频设为 private（前置）", vis[0] == 200,
          "PUT visibility=private 200", f"status={vis[0]}")
    # H56 P1-3：owner 视角（t4）为 200；本脚本只断言他人/游客仍 404。
    detail_404 = api("GET", f"/api/videos/{vid}", token=t2)[0]
    check("私密视频详情对他人 404（前置，H39 已修）", detail_404 == 404,
          "GET /api/videos/:id 404", f"status={detail_404}")
    other = collection_detail(cid, t2)
    guest = collection_detail(cid)
    check("私密视频不出现在他人合集详情", vid not in video_ids(other[1]),
          "videos 列表不含私密视频",
          f"ids={video_ids(other[1])} leaked={vid in video_ids(other[1])}")
    check("私密视频不出现在游客合集详情", vid not in video_ids(guest[1]),
          "videos 列表不含私密视频",
          f"ids={video_ids(guest[1])} leaked={vid in video_ids(guest[1])}")
    listing = list_collections(uid4)
    row = next((c for c in (listing[1] or {}).get("items") or []
                if int(c.get("id") or 0) == cid), {})
    check("合集列表 video_count 不统计私密视频",
          int(row.get("video_count", -1)) == 0,
          "video_count=0（私密视频不应计入公开合集）",
          f"video_count={row.get('video_count')}")
    check("合集详情 count 与 videos 长度自洽",
          int((other[1] or {}).get("count", -1)) == len(video_ids(other[1])),
          "count == len(videos)",
          f"count={(other[1] or {}).get('count')} len={len(video_ids(other[1]))}")

    # 缺陷 1b：仅粉丝档，未关注的他人/游客也不该看到。
    api("PUT", f"/api/videos/{vid}/visibility", token=t4,
        body={"visibility": "followers"})
    api("DELETE", f"/api/users/{uid2}/follow?followee_id={uid4}", token=t2)
    other = collection_detail(cid, t2)
    guest = collection_detail(cid)
    check("仅粉丝档：未关注者合集详情不含该视频",
          vid not in video_ids(other[1]),
          "videos 列表不含 followers 档视频",
          f"ids={video_ids(other[1])}")
    check("仅粉丝档：游客合集详情不含该视频",
          vid not in video_ids(guest[1]),
          "videos 列表不含 followers 档视频",
          f"ids={video_ids(guest[1])}")
    # 对照：已关注者应能看到（避免把可见性过滤做成了「谁都看不到」）。
    api("POST", f"/api/users/{uid2}/follow?followee_id={uid4}", token=t2)
    other = collection_detail(cid, t2)
    check("仅粉丝档：已关注者在合集详情可见（对照）", vid in video_ids(other[1]),
          "已关注者可见 followers 档视频", f"ids={video_ids(other[1])}")
    api("DELETE", f"/api/users/{uid2}/follow?followee_id={uid4}", token=t2)

    # 缺陷 1c：管理员下架后，合集里仍显示。
    api("PUT", f"/api/videos/{vid}/visibility", token=t4,
        body={"visibility": "public"})
    down = api("POST", f"/api/admin/videos/{vid}/take-down", token=t1,
               body={"taken_down": True, "reason": "H50 可见性复现"})
    check("管理员可下架视频（前置）", down[0] == 200,
          "take-down 200", f"status={down[0]} {down[1]}")
    guest = collection_detail(cid)
    check("已下架视频不出现在合集详情", vid not in video_ids(guest[1]),
          "videos 列表不含 taken_down 视频", f"ids={video_ids(guest[1])}")
    api("POST", f"/api/admin/videos/{vid}/take-down", token=t1,
        body={"taken_down": False, "reason": "H50 还原"})
    return vid


# ---------------------------------------------------------------------------
# 缺陷 2：封禁后旧 token 仍可写
# ---------------------------------------------------------------------------
def reproduce_ban_token(t1: str, uid4: int, t4: str, vid: int) -> None:
    ban = api("POST", f"/api/admin/users/{uid4}/ban", token=t1,
              body={"banned": True, "reason": "H50 封禁 token 复现"})
    check("管理员可封禁用户（前置）", ban[0] == 200,
          "ban 200", f"status={ban[0]} {ban[1]}")
    try:
        me = api("GET", "/api/auth/me", token=t4)
        check("封禁后旧 token 的 /api/auth/me 403（对照）", me[0] == 403,
              "403 account_inactive", f"status={me[0]} {me[1]}")
        relogin = api("POST", "/api/auth/login",
                      body={"account": "user04", "password": PASSWORD})
        check("封禁后重新登录 403 account_banned（对照）", relogin[0] == 403,
              "403 account_banned", f"status={relogin[0]} {relogin[1]}")
        like = api("POST", f"/api/videos/{vid}/like", token=t4)
        check("封禁后旧 token 点赞被拒", like[0] == 403,
              "403（封禁账号不能继续写）", f"status={like[0]} {like[1]}")
        comment = api("POST", f"/api/videos/{vid}/comments", token=t4,
                      body={"content": "封禁后旧 token 评论 H50"})
        check("封禁后旧 token 评论被拒", comment[0] == 403,
              "403", f"status={comment[0]} {comment[1]}")
        created = api("POST", "/api/collections", token=t4,
                      body={"title": "封禁后旧 token 建合集 H50"})
        check("封禁后旧 token 建合集被拒", created[0] == 403,
              "403", f"status={created[0]} {created[1]}")
    finally:
        unban = api("POST", f"/api/admin/users/{uid4}/ban", token=t1,
                    body={"banned": False, "reason": "H50 还原"})
        check("管理员解封成功（清理）", unban[0] == 200,
              "unban 200", f"status={unban[0]}")


# ---------------------------------------------------------------------------
# 缺陷 3：JSON \u 代理对（emoji/非 BMP）被逐半编码成 CESU-8
# ---------------------------------------------------------------------------
def reproduce_json_surrogate(t2: str, vid: int) -> None:
    """服务端 JsonField 的 \\uXXXX 分支（server/handlers.cpp:283）不合并代理对：
    每个 \\uD83C / \\uDFAC 单独 EncodeUtf8，写出 UTF-8 非法的 3 字节 CESU-8；
    该字符串进 DB 后，回显响应体也不是合法 UTF-8，标准 JSON 客户端解码失败。
    浏览器 JSON.stringify 输出原始 UTF-8，故 Web UI 不触发；API 客户端会。
    """
    title = "转义🎬标题"
    status, payload = api("POST", "/api/collections", token=t2,
                          body={"title": title}, ensure_ascii=False)
    got = str(((payload or {}).get("collection") or {}).get("title") or "")
    check("原始 UTF-8 emoji 标题正常（对照）",
          status == 201 and got == title,
          "201 且 title 与原文一致",
          f"status={status} title={got!r}")

    status, payload = api("POST", "/api/collections", token=t2,
                          body={"title": title}, ensure_ascii=True)
    got = str(((payload or {}).get("collection") or {}).get("title") or "")
    check("\\u 转义的 emoji 标题 JSON 语义等价（未损坏）",
          status == 201 and got == title and LAST_UTF8_OK,
          "201 且 title 与原文一致，响应体为合法 UTF-8",
          f"status={status} title={got!r} valid_utf8={LAST_UTF8_OK}")

    esc_comment = "评论🎬"
    status, payload = api("POST", f"/api/videos/{vid}/comments", token=t2,
                          body={"content": esc_comment}, ensure_ascii=True)
    got = str(((payload or {}).get("comment") or {}).get("content") or "")
    check("\\u 转义的 emoji 评论不损坏", status == 201 and got == esc_comment,
          "201 且 content 与原文一致",
          f"status={status} content={got!r}")

    esc_danmaku = "弹幕🎬"
    status, payload = api("POST", f"/api/videos/{vid}/danmaku", token=t2,
                          body={"content": esc_danmaku, "time_ms": 0,
                                "color": "#ffffff"}, ensure_ascii=True)
    got = str(((payload or {}).get("item") or {}).get("content") or "")
    check("\\u 转义的 emoji 弹幕不损坏", status == 201 and got == esc_danmaku,
          "201 且 content 与原文一致",
          f"status={status} content={got!r}")


def main() -> int:
    binary_src = resolve_binary()
    binary = prepare(binary_src)
    head = subprocess.run(["git", "-C", str(REPO), "rev-parse", "--short", "HEAD"],
                          capture_output=True, text=True).stdout.strip()
    print(f"[h50] HEAD={head} binary={binary_src} port={PORT} work={WORK}",
          flush=True)
    proc = start_service(binary)
    try:
        t1, u1 = login("user01")   # admin
        t2, u2 = login("user02")   # 他人
        t4, u4 = login("user04")   # 作者
        print(f"[h50] 账号 user01={u1.get('id')} user02={u2.get('id')} "
              f"user04={u4.get('id')}", flush=True)
        uid4 = int(u4.get("id") or 0)
        if uid4 <= 0:
            raise SystemExit("[h50] user04 id 异常")
        if port_open() and not health():
            raise SystemExit("[h50] 服务未就绪")
        vid = reproduce_collection_visibility(t4, uid4, t2, int(u2.get("id") or 0), t1)
        reproduce_json_surrogate(t2, vid)
        reproduce_ban_token(t1, uid4, t4, vid)
    finally:
        stop_service(proc)
        print(f"[h50] 服务已停止 port_free={not port_open()}", flush=True)

    fails = [row for row in ROWS if not row[1]]
    print(f"checks={len(ROWS)} failures={len(fails)}", flush=True)
    if fails:
        print("[h50] 修前失败项（修复后应转 PASS）:", flush=True)
        for name, _, expected, actual in fails:
            print(f"  - {name} | 期望 {expected} | 实际 {actual}", flush=True)
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
