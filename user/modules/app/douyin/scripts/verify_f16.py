#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""F16（A 报告后端 P2/P3）验收：通知去重 / 置顶默认值 / 搜索计数 / 统计自洽。

覆盖：
  A. 发布 1 个视频 → 消息中心该视频「审核通过」恰好 1 条，正文带视频标题；
     重复发布被 409 拒绝后仍 1 条；历史重复通知（同 user+type+actor+video）
     在启动迁移后收敛为每组 1 条。
  B. 新作品 pinned=false（主页 API 字段）；置顶/取消置顶回归可用。
  C. 搜索唯一关键词 → total == items 条数 == count（不再出现「30 条 · 共 37 条」）。
  D. 播放 1 次 → play_count 精确 +1；评论/点赞后计数与明细条数一致；
     末尾对副本库做一次历史计数审计（只报告，不判失败——seed 业务计数按 README
     可与明细不同，属于历史数据，不是代码缺陷）。

隔离：端口 30096、DB 副本 /var/tmp/douyin-f16（sqlite3 backup 快照，含 WAL）、
二进制副本 douyin-f16；停止只认 pid 文件 + /proc/<pid>/cmdline 中的 douyin-f16
与 config.ini 路径，禁止 pkill。可用 F16_PORT / F16_BASE / F16_BIN / F16_WORK 覆盖。

用法：python3 user/modules/app/douyin/scripts/verify_f16.py
输出：checks=N failures=0；退出码 0（全过）/ 1（有失败）。
"""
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
import urllib.parse
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
WORK = Path(os.environ.get("F16_WORK", "/var/tmp/douyin-f16"))
PORT = int(os.environ.get("F16_PORT", "30096"))
EXTERNAL_BASE = os.environ.get("F16_BASE", "").rstrip("/")
BASE = EXTERNAL_BASE or f"http://127.0.0.1:{PORT}"
DB_SRC = ROOT / "data/douyin.db"
MEDIA_SRC = ROOT / "data/media"
STATIC_DIR = ROOT / "static"
SCHEMA = ROOT / "store/schema.sql"
BIN_SRC = Path(os.environ.get(
    "F16_BIN",
    str(ROOT.parents[3] / ".build-f16-douyin/user/modules/app/douyin/douyin")))
PASSWORD = "Passw0rd!"

CHECKS = 0
FAILURES = []
STAMP = str(int(time.time()))


def check(label, ok, detail=""):
    global CHECKS
    CHECKS += 1
    print(("  ok   " if ok else "  FAIL ") + label + (f"  [{detail}]" if detail else ""))
    if not ok:
        FAILURES.append(f"{label} ({detail})" if detail else label)
    return bool(ok)


def http(method, path, body=None, token=""):
    data = json.dumps(body).encode("utf-8") if body is not None else None
    request = urllib.request.Request(BASE + path, data=data, method=method)
    if data is not None:
        request.add_header("Content-Type", "application/json")
    if token:
        request.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(request, timeout=10) as response:
            raw = response.read().decode("utf-8")
            return response.status, (json.loads(raw) if raw.strip() else {})
    except urllib.error.HTTPError as error:
        raw = error.read().decode("utf-8")
        return error.code, (json.loads(raw) if raw.strip() else {})


def login(account):
    status, data = http("POST", "/api/auth/login",
                        {"account": account, "password": PASSWORD})
    return str(data.get("token") or "") if status == 200 else ""


def health():
    try:
        with urllib.request.urlopen(BASE + "/healthz", timeout=2) as response:
            return response.status == 200
    except Exception:
        return False


def port_free():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.5)
        return sock.connect_ex(("127.0.0.1", PORT)) != 0


def stop_previous():
    """只停上一次本脚本留下的 douyin-f16；按 cmdline 中的改名二进制 + config 路径双重校验。"""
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
    if b"douyin-f16" in raw and expected_config in raw:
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
        print(f"WARN pid {pid} 的 cmdline 不是 douyin-f16 + {WORK / 'config.ini'}，跳过不杀")
    pid_file.unlink(missing_ok=True)


def snapshot_db():
    """用 sqlite3 backup API 做一致性快照（真树库有 WAL，不能直接 copy 主文件）。"""
    for suffix in ("", "-wal", "-shm"):
        path = Path(str(WORK / "douyin.db") + suffix)
        if path.exists():
            path.unlink()
    last_error = None
    for _ in range(3):
        try:
            source = sqlite3.connect(str(DB_SRC), timeout=10)
            target = sqlite3.connect(str(WORK / "douyin.db"))
            try:
                source.backup(target)
            finally:
                target.close()
                source.close()
            return
        except sqlite3.Error as error:  # 并行 agent 可能正在重写真树库，短暂重试
            last_error = error
            time.sleep(0.5)
    raise RuntimeError(f"DB 快照失败: {last_error}")


def prepare():
    WORK.mkdir(parents=True, exist_ok=True)
    for name in ("douyin.db", "douyin.db-wal", "douyin.db-shm", "server.log"):
        path = WORK / name
        if path.exists():
            path.unlink()
    snapshot_db()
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
    binary = WORK / "douyin-f16"
    shutil.copy2(BIN_SRC, binary)
    binary.chmod(0o755)
    return binary


def start_service():
    binary = prepare()
    log = (WORK / "server.log").open("wb")
    env = dict(os.environ)
    env.setdefault("DOUYIN_ADMIN_USERS", "user01")  # A：模拟审核后台再审核同一视频
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(WORK / "config.ini")],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
        env=env,
    )
    (WORK / "server.pid").write_text(str(proc.pid))
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-f16 启动失败，见 {WORK / 'server.log'}")
        if health():
            return proc
        time.sleep(0.25)
    raise RuntimeError(f"douyin-f16 15s 内未就绪，见 {WORK / 'server.log'}")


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


def publish_video(token, title, tags=None):
    status, data = http("POST", "/api/videos/draft", {
        "title": title,
        "description": "F16 自动验收",
        "tags": tags or ["F16"],
        "video_path": "media/videos/v001.mp4",
        "cover_path": "media/covers/v001.jpg",
    }, token)
    if status != 201:
        raise RuntimeError(f"创建草稿失败 status={status} body={data}")
    video_id = int(data["video"]["id"])
    status, body = http("POST", f"/api/videos/{video_id}/publish", {}, token)
    if status != 200:
        raise RuntimeError(f"发布失败 status={status} body={body}")
    return video_id


def notifications(token):
    status, data = http("GET", "/api/notifications?limit=200", token=token)
    return (data.get("items") or []) if status == 200 else []


def duplicate_groups(items):
    """同 user+type+actor+video 分组计数（system 不参与去重，排除）。"""
    groups = {}
    for item in items:
        if item.get("type") == "system":
            continue
        key = (item.get("type"), int(item.get("actor_id") or 0),
               int(item.get("video_id") or 0))
        groups[key] = groups.get(key, 0) + 1
    return {key: count for key, count in groups.items() if count > 1}


def audit_counts(db_path):
    """历史数据审计：业务计数列 vs 明细行数（只报告，不作为失败）。"""
    con = sqlite3.connect(f"file:{db_path}?mode=ro", uri=True, timeout=10)
    try:
        rows = con.execute(
            "SELECT v.id, v.like_count,"
            " (SELECT COUNT(*) FROM likes l WHERE l.video_id = v.id),"
            " v.comment_count,"
            " (SELECT COUNT(*) FROM comments c WHERE c.video_id = v.id),"
            " v.favorite_count,"
            " (SELECT COUNT(*) FROM favorites f WHERE f.video_id = v.id)"
            " FROM videos v").fetchall()
    finally:
        con.close()
    like_bad = sum(1 for row in rows if row[1] != row[2])
    comment_bad = sum(1 for row in rows if row[3] != row[4])
    favorite_bad = sum(1 for row in rows if row[5] != row[6])
    print(f"INFO 历史计数审计：{len(rows)} 个视频，like 不符 {like_bad}、"
          f"comment 不符 {comment_bad}、favorite 不符 {favorite_bad}"
          "（seed 业务计数按 README 可与明细不同，属历史数据）")


def review_notifications(token, video_id):
    return [item for item in notifications(token)
            if item.get("type") == "review"
            and int(item.get("video_id") or 0) == video_id]


def enqueue_review(video_id):
    """在副本库里造一条待审记录（模拟审核后台入队），返回 review_id。"""
    con = sqlite3.connect(str(WORK / "douyin.db"), timeout=10)
    try:
        con.execute("PRAGMA busy_timeout = 5000")
        cursor = con.execute(
            "INSERT INTO review_items(target_type, target_id, status, reason, created_at) "
            "VALUES('video', ?, 'pending', '', strftime('%s','now'))", (video_id,))
        con.commit()
        return int(cursor.lastrowid)
    finally:
        con.close()


def run_checks():
    token = login("user01")
    check("A0 user01 登录成功", bool(token))
    if not token:
        raise RuntimeError("无法登录 user01")

    # ---------------- A：审核通知恰好 1 条 ----------------
    title = f"F16 审核去重验证 {STAMP}"
    video_id = publish_video(token, title)
    reviews = review_notifications(token, video_id)
    check("A1 发布 1 个视频只产生 1 条审核通过通知", len(reviews) == 1,
          f"video={video_id} count={len(reviews)}")
    content = reviews[0].get("content", "") if reviews else ""
    check("A2 审核通知正文带视频标题（不同视频可区分）",
          title in content and "通过审核" in content, content[:60])

    # 审核后台再审核同一视频：未去重会再插一条，去重后仍合并为 1 条。
    http("GET", "/api/users/me/blocks", token=token)  # 触发社交表懒建
    review_id = enqueue_review(video_id)
    status, body = http("POST", f"/api/admin/review/{review_id}/approve", {}, token)
    check("A3 管理员审核通过接口可用", status == 200, f"status={status}")
    reviews = review_notifications(token, video_id)
    check("A4 发布 + 管理员审核后该视频仍只有 1 条审核通知", len(reviews) == 1,
          f"count={len(reviews)}")

    status, _ = http("POST", f"/api/videos/{video_id}/publish", {}, token)
    check("A5 重复发布被 409 invalid_state 拒绝", status == 409, f"status={status}")
    reviews = review_notifications(token, video_id)
    check("A6 重复发布后审核通知仍为 1 条", len(reviews) == 1,
          f"count={len(reviews)}")

    dups = duplicate_groups(notifications(token))
    check("A7 历史重复通知已收敛（同 user+type+actor+video 各 1 条）",
          not dups, f"dup_groups={dups}")

    # 同一用户对同一视频连发两条评论、反复点赞：各只留 1 条通知。
    token2 = login("user02")
    if check("A8 user02 登录成功（去重场景）", bool(token2)):
        http("POST", f"/api/videos/{video_id}/comments",
             {"content": "F16 去重验证一"}, token2)
        http("POST", f"/api/videos/{video_id}/comments",
             {"content": "F16 去重验证二"}, token2)
        comment_notifs = [
            item for item in notifications(token)
            if item.get("type") == "comment"
            and int(item.get("video_id") or 0) == video_id
            and int(item.get("actor_id") or 0) == 2]
        check("A9 同一用户对同一视频连发两条评论只留 1 条通知",
              len(comment_notifs) == 1, f"count={len(comment_notifs)}")
        for method in ("POST", "DELETE", "POST"):
            http(method, f"/api/videos/{video_id}/like", {}, token2)
        like_notifs = [
            item for item in notifications(token)
            if item.get("type") == "like"
            and int(item.get("video_id") or 0) == video_id
            and int(item.get("actor_id") or 0) == 2]
        check("A10 同一用户反复点赞同一视频只留 1 条通知",
              len(like_notifs) == 1, f"count={len(like_notifs)}")

    # ---------------- B：新作品 pinned=false ----------------
    status, data = http("GET", "/api/users/1/videos?limit=60")
    works = data.get("items") or []
    mine = [item for item in works if int(item.get("id") or 0) == video_id]
    check("B1 新作品在主页作品列表里 pinned=false",
          bool(mine) and mine[0].get("pinned") is False,
          f"pinned={mine[0].get('pinned') if mine else 'missing'}")

    status, body = http("PUT", f"/api/videos/{video_id}/pin", {"pinned": True}, token)
    check("B2 置顶接口可用（pinned=true）",
          status == 200 and body.get("pinned") is True, f"status={status}")
    status, data = http("GET", "/api/users/1/videos?limit=60")
    pinned = [item for item in (data.get("items") or [])
              if int(item.get("id") or 0) == video_id]
    check("B3 置顶后该作品 pinned=true", bool(pinned) and pinned[0].get("pinned") is True)
    status, body = http("PUT", f"/api/videos/{video_id}/pin", {"pinned": False}, token)
    check("B4 取消置顶后 pinned=false",
          status == 200 and body.get("pinned") is False, f"status={status}")

    # ---------------- C：搜索 total == returned ----------------
    keyword = f"F16搜索{STAMP}"
    for index in range(3):
        publish_video(token, f"{keyword} 第{index + 1}条")
    status, data = http(
        "GET", "/api/search?" + urllib.parse.urlencode(
            {"q": keyword, "type": "video", "limit": 30, "sort": "hot"}))
    items = data.get("items") or []
    check("C1 搜索唯一关键词命中 3 条", len(items) == 3,
          f"status={status} items={len(items)}")
    check("C2 total == items 条数（不再出现「30 条 · 共 37 条」）",
          int(data.get("total") or -1) == len(items),
          f"total={data.get('total')} items={len(items)}")
    check("C3 count == items 条数", int(data.get("count") or -1) == len(items),
          f"count={data.get('count')}")

    # ---------------- D：播放/互动计数自洽 ----------------
    # 用独立新视频，避免 A 段已产生的评论/点赞干扰计数断言。
    detail_id = publish_video(token, f"F16 统计自洽验证 {STAMP}")
    status, before = http("GET", f"/api/videos/{detail_id}")
    play_before = int(before.get("play_count") or 0)
    status, event = http("POST", "/api/events",
                         {"event": "play", "target": f"video:{detail_id}"}, token)
    status, after = http("GET", f"/api/videos/{detail_id}")
    play_after = int(after.get("play_count") or 0)
    check("D1 播放 1 次 play_count 精确 +1",
          status == 200 and play_after == play_before + 1,
          f"{play_before}->{play_after} event={event.get('play_count')}")

    if token2:
        http("POST", f"/api/videos/{detail_id}/comments",
             {"content": "F16 统计自洽验证"}, token2)
        status, detail = http("GET", f"/api/videos/{detail_id}")
        status, comments = http("GET", f"/api/videos/{detail_id}/comments?limit=50")
        comment_items = comments.get("items") or []
        check("D2 评论后 comment_count == 评论列表条数",
              int(detail.get("comment_count") or 0) == len(comment_items),
              f"count={detail.get('comment_count')} items={len(comment_items)}")
        http("POST", f"/api/videos/{detail_id}/like", {}, token2)
        status, detail = http("GET", f"/api/videos/{detail_id}")
        check("D3 点赞后 like_count == 1（明细 1 行）",
              int(detail.get("like_count") or 0) == 1,
              f"like_count={detail.get('like_count')}")
        http("DELETE", f"/api/videos/{detail_id}/like", token=token2)
        status, detail = http("GET", f"/api/videos/{detail_id}")
        check("D4 取消点赞后 like_count 回到 0",
              int(detail.get("like_count") or 0) == 0,
              f"like_count={detail.get('like_count')}")

    audit_counts(WORK / "douyin.db")


def main():
    proc = None
    try:
        if not EXTERNAL_BASE:
            stop_previous()
            if not port_free():
                print(f"FAIL 端口 {PORT} 被占用且不是本脚本的 douyin-f16；"
                      "请设置 F16_PORT 或先释放端口")
                return 1
            proc = start_service()
            print(f"INFO 测试服务 {BASE}（DB 副本 {WORK / 'douyin.db'}）")
        elif not health():
            print(f"FAIL 外部服务 {BASE} 不健康，请检查 F16_BASE")
            return 1
        run_checks()
    except Exception as error:  # 启动/HTTP 异常也要给出明确失败
        check("X1 验收流程未抛异常", False, f"{type(error).__name__}: {error}")
    finally:
        stop_service(proc)

    print(f"checks={CHECKS} failures={len(FAILURES)}")
    for item in FAILURES:
        print(f"  - {item}")
    return 0 if not FAILURES else 1


if __name__ == "__main__":
    sys.exit(main())
