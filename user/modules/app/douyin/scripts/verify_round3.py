# -*- coding: utf-8 -*-
"""抖音第三轮 9 bug 回归验证（HTTP 层，可在本地 127.0.0.1:30080 重复执行）。

覆盖：
  BUG-1 上传→转码→发布→feed 闭环 + 失败错误脱敏（伪 mp4）
  BUG-2 取消关注（DELETE /api/users/:id/follow）
  BUG-3 回复通知收件人 = 被回复评论作者
  BUG-4 点赞通知视频作者
  BUG-9 新粉丝通知被关注者
  BUG-6 普通用户 /api/admin/* 403（BUG-6 in 文档 = 审核后台越权）
  BUG-7 feed 过滤文件缺失 / 转码失败的坏视频

用法：python3 user/modules/app/douyin/scripts/verify_round3.py
退出码 0 = 全部通过；非 0 = 失败项。
"""
import json
import os
import sqlite3
import sys
import time
import urllib.error
import urllib.request
import uuid
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parents[1]
BASE = os.environ.get("DOUYIN_BASE", "http://127.0.0.1:30011")
VIDEO = ROOT / "data" / "media" / "videos" / "v001.mp4"
DB = ROOT / "data" / "douyin.db"

results = []


def check(name, ok, detail=""):
    results.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


def req(method, path, body=None, token=None, raw=False):
    headers = {"Accept": "application/json"}
    data = None
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = "Bearer " + token
    request = urllib.request.Request(BASE + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=120) as response:
            payload = response.read()
            return response.status, payload if raw else json.loads(payload or b"{}")
    except urllib.error.HTTPError as exc:
        payload = exc.read()
        try:
            parsed = json.loads(payload or b"{}")
        except Exception:
            parsed = {"raw": payload.decode("utf-8", "replace")}
        return exc.code, parsed


def login(account):
    status, data = req("POST", "/api/auth/login",
                       {"account": account, "password": "Passw0rd!"})
    assert status == 200, (account, status, data)
    return data["token"]


def multipart_upload(token, title, video_bytes, filename="v001.mp4"):
    boundary = "----r3" + uuid.uuid4().hex
    parts = []
    for name, value in [("title", title), ("description", "第三轮回归"),
                        ("tags", "旅行")]:
        parts.append(
            f'--{boundary}\r\nContent-Disposition: form-data; name="{name}"\r\n\r\n'
            f"{value}\r\n".encode()
        )
    parts.append(
        f'--{boundary}\r\nContent-Disposition: form-data; name="video"; '
        f'filename="{filename}"\r\nContent-Type: video/mp4\r\n\r\n'.encode()
        + video_bytes
        + b"\r\n"
    )
    parts.append(f"--{boundary}--\r\n".encode())
    request = urllib.request.Request(
        BASE + "/api/videos",
        data=b"".join(parts),
        headers={
            "Authorization": "Bearer " + token,
            "Content-Type": "multipart/form-data; boundary=" + boundary,
            "Idempotency-Key": "verify-r3-" + uuid.uuid4().hex,
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=180) as response:
            return response.status, json.loads(response.read() or b"{}")
    except urllib.error.HTTPError as exc:
        return exc.code, json.loads(exc.read() or b"{}")


def notifications(token, limit=50):
    status, data = req("GET", f"/api/notifications?limit={limit}", token=token)
    assert status == 200, (status, data)
    return data


def main():
    token1 = login("user01")
    token2 = login("user02")
    token3 = login("user03")

    # --- BUG-2：取消关注 + 再关注 ---
    status, before = req("GET", "/api/users/2", token=token1)
    was_following = bool(before.get("is_following"))
    if not was_following:
        req("POST", "/api/users/1/follow?followee_id=2", token=token1)
    status, data = req("DELETE", "/api/users/1/follow?followee_id=2", token=token1)
    status2, after = req("GET", "/api/users/2", token=token1)
    check("BUG-2 取消关注", status == 200 and data.get("removed") is True
          and after.get("is_following") is False,
          f"DELETE={status} removed={data.get('removed')} is_following={after.get('is_following')}")

    # --- BUG-9：user03 关注 user02 → user02 收到 follow 通知 ---
    req("DELETE", "/api/users/3/follow?followee_id=2", token=token3)
    n2_before = notifications(token2)
    req("POST", "/api/users/3/follow?followee_id=2", token=token3)
    n2_after = notifications(token2)
    follow_items = [item for item in n2_after["items"]
                    if item.get("type") == "follow" and "橘猫日记" in item.get("content", "")]
    check("BUG-9 新粉丝通知", n2_after["unread"] >= n2_before["unread"] + 1 and follow_items,
          f"unread {n2_before['unread']}->{n2_after['unread']} items={len(follow_items)}")

    # --- BUG-3：user01 评论 video 2（作者 user02），user02 回复 → user01 收通知 ---
    stamp = str(int(time.time()))[-6:]
    status, comment = req("POST", "/api/videos/2/comments",
                          {"content": f"R3评论{stamp}"}, token=token1)
    comment_id = (comment.get("comment") or {}).get("id")
    n1_before = notifications(token1)
    n2_before_reply = notifications(token2)
    max1_before = max([int(item["id"]) for item in n1_before["items"]] or [0])
    max2_before = max([int(item["id"]) for item in n2_before_reply["items"]] or [0])
    status2, reply = req("POST", "/api/videos/2/comments",
                         {"content": f"R3回复{stamp}", "reply_to": comment_id}, token=token2)
    n1_after = notifications(token1)
    n2_after_reply = notifications(token2)
    reply_to_u1 = [item for item in n1_after["items"]
                   if item.get("type") == "reply" and int(item["id"]) > max1_before]
    wrong = [item for item in n2_after_reply["items"]
             if item.get("type") == "reply" and int(item["id"]) > max2_before]
    check("BUG-3 回复通知收件人", bool(reply_to_u1) and not wrong,
          f"u01_reply={len(reply_to_u1)} u02_wrong={len(wrong)}")

    # --- BUG-4：user02 点赞 user01 的 video 31 → user01 收 like 通知 ---
    req("DELETE", "/api/videos/31/like", token=token2)
    n1_before_like = notifications(token1)
    status, _ = req("POST", "/api/videos/31/like", token=token2)
    n1_after_like = notifications(token1)
    like_items = [item for item in n1_after_like["items"]
                  if item.get("type") == "like" and "背包客阿远" in item.get("content", "")
                  and "video" not in item]
    likes = [item for item in n1_after_like["items"]
             if item.get("type") == "like" and "背包客阿远" in item.get("content", "")]
    check("BUG-4 点赞通知作者", status == 200 and bool(likes),
          f"like_notify={len(likes)} unread {n1_before_like['unread']}->{n1_after_like['unread']}")

    # --- BUG-6（文档编号）：普通用户访问 /api/admin/* 必须 403 ---
    admin_status = []
    for path in ["/api/admin/users?limit=1", "/api/admin/stats", "/api/admin/audit?limit=1",
                 "/api/admin/review/queue?status=pending&limit=1", "/api/admin/reports?limit=1"]:
        status, _ = req("GET", path, token=token1)
        admin_status.append(status)
    status_who, who = req("GET", "/api/admin/whoami", token=token1)
    check("BUG-6 审核后台越权", all(code == 403 for code in admin_status)
          and who.get("is_admin") is False,
          f"codes={admin_status} whoami={who.get('is_admin')}")

    # --- BUG-7（文档编号）：feed 过滤文件缺失 / 转码失败 ---
    conn = sqlite3.connect(str(DB), timeout=10)
    conn.execute("PRAGMA busy_timeout=5000")
    missing_id = None
    failed_id = None
    try:
        cur = conn.execute(
            "INSERT INTO videos(author_id,title,video_path,cover_path,duration_ms,status,created_at)"
            " VALUES(1,'R3缺文件坏视频','media/videos/r3_missing.mp4',"
            "'media/covers/r3_missing.jpg',8000,'published',strftime('%s','now'))")
        missing_id = cur.lastrowid
        cur = conn.execute(
            "INSERT INTO videos(author_id,title,video_path,cover_path,duration_ms,status,created_at)"
            " VALUES(1,'R3转码失败坏视频','media/videos/v002.mp4',"
            "'media/covers/v002.jpg',8000,'published',strftime('%s','now'))")
        failed_id = cur.lastrowid
        conn.execute(
            "INSERT OR REPLACE INTO video_uploads(video_id,original_path,transcode_status,"
            "transcode_error,created_at) VALUES(?,'media/videos/v002.mp4','failed','ffmpeg failed',"
            "strftime('%s','now'))", (failed_id,))
        conn.commit()
        status, feed = req("GET", "/api/feed?tab=recommend&limit=100", token=token1)
        ids = {int(item["id"]) for item in feed.get("items", [])}
        check("BUG-7 feed 过滤坏视频", status == 200 and missing_id not in ids
              and failed_id not in ids,
              f"missing={missing_id} failed={failed_id} in_feed={missing_id in ids}/{failed_id in ids}")
    finally:
        if missing_id:
            conn.execute("DELETE FROM videos WHERE id = ?", (missing_id,))
        if failed_id:
            conn.execute("DELETE FROM video_uploads WHERE video_id = ?", (failed_id,))
            conn.execute("DELETE FROM videos WHERE id = ?", (failed_id,))
        conn.commit()
        conn.close()

    # --- BUG-1：错误脱敏（伪 mp4 不应把 ffprobe/sh 细节回显） ---
    status, data = multipart_upload(token1, f"R3伪视频{stamp}", b"not a real mp4")
    detail = str(data.get("detail", ""))
    check("BUG-1 上传错误脱敏", status == 400 and "ffprobe" not in detail
          and "sh:" not in detail and "not found" not in detail,
          f"status={status} detail={detail[:80]}")

    # --- BUG-1：上传→转码→发布→feed 闭环 ---
    video_bytes = VIDEO.read_bytes()
    status, data = multipart_upload(token1, f"R3闭环{stamp}", video_bytes)
    video_id = data.get("video_id") or (data.get("video") or {}).get("id")
    state = ""
    if status in (200, 201, 202) and video_id:
        for _ in range(120):
            _, task = req("GET", f"/api/videos/{video_id}/status", token=token1)
            state = task.get("state", "")
            if state in ("done", "failed"):
                break
            time.sleep(0.5)
        pub_status, pub = req("POST", f"/api/videos/{video_id}/publish", token=token1)
        _, feed = req("GET", "/api/feed?tab=recommend&limit=100")
        ids = {int(item["id"]) for item in feed.get("items", [])}
        check("BUG-1 上传→转码→发布→feed 闭环",
              status in (200, 201, 202) and state == "done" and pub_status == 200
              and video_id in ids,
              f"upload={status} video={video_id} transcode={state} publish={pub_status} in_feed={video_id in ids}")
    else:
        check("BUG-1 上传→转码→发布→feed 闭环", False,
              f"upload={status} resp={str(data)[:120]}")

    # 清理：恢复 user01 对 user02 的关注（若原来关注），取消测试点赞/关注
    req("DELETE", "/api/videos/31/like", token=token2)
    req("DELETE", "/api/users/3/follow?followee_id=2", token=token3)
    if was_following:
        req("POST", "/api/users/1/follow?followee_id=2", token=token1)

    failed = [name for name, ok, _ in results if not ok]
    print(f"\nSUMMARY total={len(results)} passed={len(results) - len(failed)} failed={len(failed)}")
    if failed:
        print("FAILED: " + ", ".join(failed))
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
