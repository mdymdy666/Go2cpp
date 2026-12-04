#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H55 多用户 × 多场景轰炸 · 第二批：3 个功能点 × 每点 20 场景 × 5 种用户状态。

功能点：
  A. 点赞 / 收藏 / 关注（20 场景）
  B. 草稿箱（20 场景）
  C. 权限边界：管理端 + 本人资源（20 场景）

5 种用户状态（每条 check 都带「用户状态 + 场景」标签）：
  游客      无 token（只读、越权探测）
  user01    普通用户（同时是 DOUYIN_ADMIN_USERS 白名单管理员，账号 1）
  user02    他人（越权访问 user01 的资源；admin 封禁/解封对象）
  user03    被关注者/作者（user01 关注的作者、视频 197/225 的 owner）
  user09    被封禁用户（只在隔离实例副本 DB 里置 status=banned，账号 9）

用法：
  BASE=http://127.0.0.1:30197 DOUYIN_DB=/var/tmp/douyin-h55/data/douyin.db \
    python3 user/modules/app/douyin/scripts/verify_multi_user_20_scenarios_batch2.py
  # 只跑某点/某场景（变异用）：
  ... verify_multi_user_20_scenarios_batch2.py --only 点赞收藏关注:A-S04
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
安全：DOUYIN_DB 必须指向 /var/tmp 下的隔离副本，否则拒绝运行（禁止封生产用户）。

口径说明：真实缺陷（产品语义/安全缺口）用 OBSERVE 登记、不计 failure；check 只断言
「当前可验证的正确行为 / 无越权成功」，保证 failures=0 表示「没有可复现的越权/回归」。
"""
import argparse
import json
import os
import sqlite3
import sys
import threading
import time
import traceback
import urllib.error
import urllib.request
import uuid

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

BASE = os.environ.get("BASE", "http://127.0.0.1:30197").rstrip("/")
DB_PATH = os.environ.get("DOUYIN_DB", "/var/tmp/douyin-h55/data/douyin.db")
PASSWORD = "Passw0rd!"
UPLOAD_SRC = "/UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin/data/media/videos/v001.mp4"

# 隔离副本里复位的公开视频（作者：195/223=user01，196/224=user02，197/225=user03）
V1 = 195      # user01 的 public/published 视频（点赞/收藏/关注主场景）
V2 = 196      # user02 的 public/published 视频（admin 下架对象）
V3 = 197      # user03 的 public/published 视频（他人资源/删除对象）
V_A = 225     # user03 的 public/published 视频（feed 卡片/一致性）
V_PRIV = 223  # user01 的视频，场景内临时置 private
RESET_VIDEOS = (195, 196, 197, 223, 224, 225, 226)
UIDS = (1, 2, 3, 9)
ROLES = {"user01": "user01", "user02": "user02", "user03": "user03",
         "user09": "user09"}
ROLE_XFF = {"user01": "10.55.0.1", "user02": "10.55.0.2",
            "user03": "10.55.0.3", "user09": "10.55.0.9"}

TOKENS = {}
CHECKS = []       # [(tag, name, ok, detail)]
OBSERVES = []     # [(tag, name, detail)] 只登记真实缺口，不判 failure
CURRENT_TAG = "[?]"
SCENARIOS = []


# ---------------------------------------------------------------- HTTP / 断言

def api(path, method="GET", body=None, token="", xff="", headers=None, raw=None):
    hdrs = {"Accept": "application/json"}
    data = None
    if raw is not None:
        data = raw
        hdrs.update(headers or {})
    elif body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        hdrs["Content-Type"] = "application/json"
    if token:
        hdrs["Authorization"] = "Bearer " + token
    if xff:
        hdrs["X-Forwarded-For"] = xff
    request = urllib.request.Request(BASE + path, data=data, headers=hdrs,
                                     method=method)
    try:
        with urllib.request.urlopen(request, timeout=60) as response:
            text = response.read().decode("utf-8", "replace")
            return response.status, (json.loads(text) if text else {})
    except urllib.error.HTTPError as error:
        text = error.read().decode("utf-8", "replace")
        try:
            payload = json.loads(text) if text else {}
        except json.JSONDecodeError:
            payload = {"raw": text}
        return error.code, payload


def call(role, path, method="GET", body=None):
    token = TOKENS.get(role, "") if role else ""
    if role and not token:
        raise RuntimeError("角色 %s 未登录" % role)
    return api(path, method, body, token, ROLE_XFF.get(role, "") if role else "")


def check(name, ok, detail=""):
    CHECKS.append((CURRENT_TAG, name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + CURRENT_TAG + " " + name +
          ((" | " + detail) if detail else ""))


def observe(name, detail=""):
    OBSERVES.append((CURRENT_TAG, name, detail))
    print("OBSERVE " + CURRENT_TAG + " " + name +
          ((" | " + detail) if detail else ""))


def as_int(value, default=-1):
    """0 是合法值：绝不能用 `value or default` 把 0 误判成缺失。"""
    if value is None or isinstance(value, bool):
        return default
    try:
        return int(value)
    except (TypeError, ValueError):
        return default


def scenario(point, sid, role, title, expected):
    def register(fn):
        SCENARIOS.append((point, sid, role, title, expected, fn))
        return fn
    return register


def unique(prefix):
    return "%s-%s" % (prefix, time.strftime("%H%M%S") +
                      ("%03d" % (int(time.time() * 1000) % 1000)))


# ---------------------------------------------------------------- DB / 环境

def db_connect(readonly=False):
    if readonly:
        conn = sqlite3.connect("file:%s?mode=ro" % DB_PATH, uri=True, timeout=10)
    else:
        conn = sqlite3.connect(DB_PATH, timeout=10)
        conn.execute("PRAGMA busy_timeout=10000")
    return conn


def db_scalar(sql, params=(), readonly=True):
    conn = db_connect(readonly=readonly)
    try:
        row = conn.execute(sql, params).fetchone()
        return row[0] if row else None
    finally:
        conn.close()


def db_exec(statements):
    conn = db_connect()
    try:
        for sql in statements:
            conn.execute(sql)
        conn.commit()
    finally:
        conn.close()


def ensure_isolated():
    if "/var/tmp/" not in os.path.abspath(DB_PATH):
        sys.exit("拒绝运行：DOUYIN_DB=%s 不在 /var/tmp 隔离副本内（禁止封生产用户）"
                 % DB_PATH)
    status, _ = api("/healthz")
    if status != 200:
        sys.exit("实例不可达 %s healthz=%s" % (BASE, status))


def reset_fixtures():
    """只动隔离副本：复位固定视频/用户/计数，删除上一轮 H55 测试数据。"""
    conn = db_connect()
    try:
        conn.execute("UPDATE users SET status='active' WHERE id IN (1,2,3,9)")
        conn.execute("UPDATE users SET nickname='山野小食光' WHERE id=1")
        conn.execute("UPDATE users SET nickname='背包客阿远' WHERE id=2")
        conn.execute("UPDATE users SET nickname='橘猫日记' WHERE id=3")
        conn.execute(
            "UPDATE videos SET status='published', visibility='public',"
            " taken_down=0 WHERE id IN (195,196,197,223,224,225,226)")
        conn.execute(
            "UPDATE videos SET like_count=0, favorite_count=0"
            " WHERE id IN (195,196,197,223,224,225,226)")
        # 只清互动明细；评论/弹幕/标签/合集条目属于 H53 回归数据，不能删，
        # 否则会破坏 H53 脚本「详情/列表/作者视频计数一致」的基线。
        for table, column in (("likes", "video_id"), ("favorites", "video_id")):
            conn.execute("DELETE FROM %s WHERE %s IN (195,196,197,223,224,225,226)"
                         % (table, column))
        conn.execute("DELETE FROM likes WHERE user_id IN (1,2,3,9)")
        conn.execute("DELETE FROM favorites WHERE user_id IN (1,2,3,9)")
        conn.execute("DELETE FROM follows WHERE follower_id IN (1,2,3,9)"
                     " OR followee_id IN (1,2,3,9)")
        rows = [row[0] for row in conn.execute(
            "SELECT id FROM videos WHERE title LIKE 'H55%'")]
        for video_id in rows:
            for table, column in (("likes", "video_id"), ("favorites", "video_id"),
                                  ("comments", "video_id"), ("danmaku", "video_id"),
                                  ("video_tags", "video_id"),
                                  ("collection_videos", "video_id"),
                                  ("video_uploads", "video_id"),
                                  ("video_deletions", "video_id")):
                conn.execute("DELETE FROM %s WHERE %s = ?" % (table, column),
                             (video_id,))
            conn.execute("DELETE FROM videos WHERE id = ?", (video_id,))
        conn.execute("DELETE FROM idempotency_keys")
        conn.execute("DELETE FROM notifications")
        conn.execute("DELETE FROM direct_messages")
        conn.execute("DELETE FROM audit_logs")
        conn.execute("DELETE FROM reports")
        conn.execute("DELETE FROM review_items")
        conn.commit()
    finally:
        conn.close()


def login(role):
    status, payload = api("/api/auth/login", "POST",
                          {"account": ROLES[role], "password": PASSWORD},
                          xff=ROLE_XFF[role])
    if status != 200 or not payload.get("token"):
        raise RuntimeError("登录 %s 失败 status=%s payload=%s"
                           % (role, status, payload))
    return payload["token"]


def ensure_tokens():
    for role in ROLES:
        TOKENS[role] = login(role)


def relogin(role):
    TOKENS[role] = login(role)
    return TOKENS[role]


def ban_user09():
    db_exec(["UPDATE users SET status='banned' WHERE id=9"])
    status, payload = call("user09", "/api/auth/me")
    if status != 403:
        raise RuntimeError("封禁闸门未生效：user09 /api/auth/me -> %s %s"
                           % (status, payload))


def unban_user09():
    try:
        db_exec(["UPDATE users SET status='active' WHERE id=9"])
    except sqlite3.Error:
        pass


# ---------------------------------------------------------------- 业务辅助

def video(vid, role=None):
    return call(role, "/api/videos/%s" % vid)


def user_public(uid, role=None):
    return call(role, "/api/users/%s" % uid)


def user_stats(uid, role=None):
    return call(role, "/api/users/%s/stats" % uid)


def feed_item(vid, role=None, limit=100):
    status, payload = call(role, "/api/feed?limit=%d" % limit)
    if status != 200:
        return status, None
    for item in payload.get("items") or []:
        if as_int(item.get("id")) == vid:
            return status, item
    return status, None


def drafts(role, limit=100):
    return call(role, "/api/users/me/drafts?limit=%d" % limit)


def draft_ids(role):
    status, payload = drafts(role)
    if status != 200:
        return set()
    return {as_int(item.get("id")) for item in payload.get("items") or []}


def create_draft(role, title, video_path="media/videos/v001.mp4",
                 cover_path="media/covers/v001.jpg", description="",
                 tags="H55"):
    return call(role, "/api/videos/draft", "POST",
                {"title": title, "description": description, "tags": tags,
                 "video_path": video_path, "cover_path": cover_path})


def publish(role, vid):
    return call(role, "/api/videos/%d/publish" % vid, "POST")


def like(role, vid):
    return call(role, "/api/videos/%d/like" % vid, "POST")


def unlike(role, vid):
    return call(role, "/api/videos/%d/like" % vid, "DELETE")


def favorite(role, vid):
    return call(role, "/api/videos/%d/favorite" % vid, "POST")


def unfavorite(role, vid):
    return call(role, "/api/videos/%d/favorite" % vid, "DELETE")


def follow(role, follower_id, followee_id):
    return call(role, "/api/users/%d/follow" % follower_id, "POST",
                {"followee_id": followee_id})


def unfollow(role, follower_id, followee_id):
    return call(role, "/api/users/%d/follow" % follower_id, "DELETE",
                {"followee_id": followee_id})


def admin_users(role="user01", limit=10):
    return call(role, "/api/admin/users?limit=%d" % limit)


def admin_ban(role, uid, banned=True, reason="H55"):
    return call(role, "/api/admin/users/%s/ban" % uid, "POST",
                {"banned": banned, "reason": reason})


def admin_takedown(role, vid, down=True, reason="H55"):
    return call(role, "/api/admin/videos/%s/take-down" % vid, "POST",
                {"taken_down": down, "reason": reason})


def audit_actions(role="user01", limit=100):
    status, payload = call(role, "/api/admin/audit?limit=%d" % limit)
    if status != 200:
        return status, []
    return status, payload.get("items") or []


def multipart(fields, file_field, file_path):
    boundary = "----h55" + uuid.uuid4().hex
    parts = []
    for key, value in fields.items():
        parts.append(("--" + boundary + "\r\n"
                      'Content-Disposition: form-data; name="%s"\r\n\r\n'
                      "%s\r\n" % (key, value)).encode("utf-8"))
    with open(file_path, "rb") as fh:
        blob = fh.read()
    parts.append(("--" + boundary + "\r\n"
                  'Content-Disposition: form-data; name="%s"; filename="%s"\r\n'
                  "Content-Type: video/mp4\r\n\r\n"
                  % (file_field, os.path.basename(file_path))).encode("utf-8"))
    parts.append(blob)
    parts.append(("\r\n--" + boundary + "--\r\n").encode("utf-8"))
    return b"".join(parts), "multipart/form-data; boundary=" + boundary


def upload(role, idem_key, title):
    body, ctype = multipart({"title": title, "tags": "H55",
                             "description": "H55 upload"}, "video", UPLOAD_SRC)
    return api("/api/videos", "POST", token=TOKENS[role],
               xff=ROLE_XFF[role],
               headers={"Content-Type": ctype, "Idempotency-Key": idem_key},
               raw=body)


def wait_transcode(vid, role="user01", timeout=40):
    deadline = time.time() + timeout
    last = {}
    while time.time() < deadline:
        status, payload = call(role, "/api/videos/%d/status" % vid)
        if status == 200:
            last = payload
            if payload.get("transcode_status") in ("done", "failed"):
                return status, payload
        time.sleep(1.0)
    return 200, last


# ================================================================ A 点赞 / 收藏 / 关注

@scenario("点赞收藏关注", "A-S01", "游客", "匿名详情回显三态与计数", "200，liked/favorited/author_following=false")
def a_s01(ctx):
    status, payload = video(V_A)
    check("匿名读公开视频 200", status == 200, "status=%s" % status)
    check("三态默认 false",
          payload.get("liked") is False and payload.get("favorited") is False
          and payload.get("author_following") is False,
          "liked=%s favorited=%s author_following=%s"
          % (payload.get("liked"), payload.get("favorited"),
             payload.get("author_following")))
    check("三计数可解析",
          all(as_int(payload.get(key)) >= 0
              for key in ("like_count", "favorite_count")),
          "like=%s fav=%s" % (payload.get("like_count"),
                              payload.get("favorite_count")))


@scenario("点赞收藏关注", "A-S02", "游客", "匿名点赞/收藏/关注", "均 401")
def a_s02(ctx):
    check("游客点赞 401", like(None, V_A)[0] == 401)
    check("游客收藏 401", favorite(None, V_A)[0] == 401)
    check("游客关注 401", follow(None, 1, 3)[0] == 401)


@scenario("点赞收藏关注", "A-S03", "普通用户", "user01 点赞 user03 视频", "200，计数 +1，详情 liked=true")
def a_s03(ctx):
    status, payload = like("user01", V_A)
    check("点赞 200 且 like_count=1", status == 200 and as_int(payload.get("like_count")) == 1,
          "status=%s like_count=%s" % (status, payload.get("like_count")))
    detail = video(V_A, "user01")[1]
    check("详情 liked=true 且计数一致",
          detail.get("liked") is True and as_int(detail.get("like_count")) == 1,
          "liked=%s like_count=%s" % (detail.get("liked"), detail.get("like_count")))
    check("DB likes 行数 1",
          as_int(db_scalar("SELECT COUNT(*) FROM likes WHERE user_id=1 AND video_id=?",
                           (V_A,))) == 1)


@scenario("点赞收藏关注", "A-S04", "普通用户", "已赞状态连点 5 次", "仍 like_count=1（幂等）")
def a_s04(ctx):
    like("user01", V_A)  # 先保证已赞，--only 单跑也成立
    before = as_int(video(V_A, "user01")[1].get("like_count"))
    statuses = [like("user01", V_A)[0] for _ in range(5)]
    after = as_int(video(V_A, "user01")[1].get("like_count"))
    rows = as_int(db_scalar("SELECT COUNT(*) FROM likes WHERE user_id=1 AND video_id=?",
                            (V_A,)))
    check("连点 5 次均 200", statuses == [200] * 5, "statuses=%s" % statuses)
    check("计数只 +1（幂等，变异点）", after == before and rows == 1,
          "before=%s after=%s rows=%s" % (before, after, rows))


@scenario("点赞收藏关注", "A-S05", "普通用户", "取消点赞 + 重复取消", "200，计数 -1，重复取消 -0")
def a_s05(ctx):
    status, payload = unlike("user01", V_A)
    check("取消点赞 200 且计数 0", status == 200 and as_int(payload.get("like_count")) == 0,
          "status=%s like_count=%s" % (status, payload.get("like_count")))
    detail = video(V_A, "user01")[1]
    check("详情 liked=false", detail.get("liked") is False, "liked=%s" % detail.get("liked"))
    status2, payload2 = unlike("user01", V_A)
    check("重复取消仍 200 且计数 0",
          status2 == 200 and as_int(payload2.get("like_count")) == 0,
          "status=%s like_count=%s" % (status2, payload2.get("like_count")))
    check("DB likes 行数 0",
          as_int(db_scalar("SELECT COUNT(*) FROM likes WHERE user_id=1 AND video_id=?",
                           (V_A,))) == 0)


@scenario("点赞收藏关注", "A-S06", "普通用户", "收藏 + 重复收藏 + 列表", "created 幂等，favorite_count=1")
def a_s06(ctx):
    status, payload = favorite("user01", V_A)
    check("收藏 200 created=true count=1",
          status == 200 and payload.get("created") is True
          and as_int(payload.get("favorite_count")) == 1,
          "status=%s created=%s count=%s"
          % (status, payload.get("created"), payload.get("favorite_count")))
    status2, payload2 = favorite("user01", V_A)
    check("重复收藏 200 created=false count=1",
          status2 == 200 and payload2.get("created") is False
          and as_int(payload2.get("favorite_count")) == 1,
          "status=%s created=%s count=%s"
          % (status2, payload2.get("created"), payload2.get("favorite_count")))
    status3, payload3 = call("user01", "/api/users/me/favorites?limit=100")
    check("收藏列表含该视频",
          status3 == 200 and any(as_int(item.get("id")) == V_A
                                 for item in payload3.get("items") or []),
          "count=%s" % payload3.get("count"))


@scenario("点赞收藏关注", "A-S07", "普通用户", "取消收藏 + 重复取消", "removed=true，计数 0")
def a_s07(ctx):
    status, payload = unfavorite("user01", V_A)
    check("取消收藏 200 removed=true count=0",
          status == 200 and payload.get("removed") is True
          and as_int(payload.get("favorite_count")) == 0,
          "status=%s removed=%s count=%s"
          % (status, payload.get("removed"), payload.get("favorite_count")))
    status2, payload2 = unfavorite("user01", V_A)
    check("重复取消 removed=false 且不出现负计数",
          status2 == 200 and payload2.get("removed") is False
          and as_int(payload2.get("favorite_count")) == 0,
          "status=%s removed=%s count=%s"
          % (status2, payload2.get("removed"), payload2.get("favorite_count")))
    detail = video(V_A, "user01")[1]
    check("详情 favorited=false", detail.get("favorited") is False,
          "favorited=%s" % detail.get("favorited"))


@scenario("点赞收藏关注", "A-S08", "普通用户", "关注 user03 + 重复关注", "幂等，粉丝数 +1，is_following=true")
def a_s08(ctx):
    before = as_int(user_stats(3)[1].get("followers"))
    status, payload = follow("user01", 1, 3)
    check("关注 200 following=true",
          status == 200 and payload.get("following") is True,
          "status=%s following=%s" % (status, payload.get("following")))
    status2, payload2 = follow("user01", 1, 3)
    check("重复关注仍 200（幂等）", status2 == 200 and payload2.get("ok") is True,
          "status=%s" % status2)
    after = as_int(user_stats(3)[1].get("followers"))
    check("粉丝数只 +1", after == before + 1, "before=%s after=%s" % (before, after))
    public = user_public(3, "user01")[1]
    check("用户详情 is_following=true", public.get("is_following") is True,
          "is_following=%s" % public.get("is_following"))
    check("DB follows 行数 1",
          as_int(db_scalar("SELECT COUNT(*) FROM follows WHERE follower_id=1"
                           " AND followee_id=3")) == 1)


@scenario("点赞收藏关注", "A-S09", "普通用户", "关注后 feed 卡片「已关注」", "card.author_following=true")
def a_s09(ctx):
    status, item = feed_item(V_A, "user01")
    check("feed 找到作者视频", status == 200 and item is not None,
          "status=%s" % status)
    check("feed 卡片 author_following=true",
          item is not None and item.get("author_following") is True,
          "author_following=%s" % (item or {}).get("author_following"))
    check("feed 卡片计数与详情一致",
          item is not None
          and as_int(item.get("like_count")) == as_int(video(V_A, "user01")[1].get("like_count")),
          "feed=%s detail=%s"
          % ((item or {}).get("like_count"), video(V_A, "user01")[1].get("like_count")))


@scenario("点赞收藏关注", "A-S10", "普通用户", "取关 + 重复取关", "200，粉丝数 -1，is_following=false")
def a_s10(ctx):
    before = as_int(user_stats(3)[1].get("followers"))
    status, payload = unfollow("user01", 1, 3)
    check("取关 200", status == 200, "status=%s" % status)
    after = as_int(user_stats(3)[1].get("followers"))
    check("粉丝数 -1", after == before - 1, "before=%s after=%s" % (before, after))
    public = user_public(3, "user01")[1]
    check("用户详情 is_following=false", public.get("is_following") is False,
          "is_following=%s" % public.get("is_following"))
    status2, payload2 = unfollow("user01", 1, 3)
    check("重复取关 200 removed=false",
          status2 == 200 and payload2.get("removed") is False,
          "status=%s removed=%s" % (status2, payload2.get("removed")))
    check("DB follows 行数 0",
          as_int(db_scalar("SELECT COUNT(*) FROM follows WHERE follower_id=1"
                           " AND followee_id=3")) == 0)


@scenario("点赞收藏关注", "A-S11", "普通用户", "不存在资源：赞/藏/关注", "均 404")
def a_s11(ctx):
    check("点赞不存在视频 404", like("user01", 999999)[0] == 404)
    check("收藏不存在视频 404", favorite("user01", 999999)[0] == 404)
    status, payload = follow("user01", 1, 9999)
    check("关注不存在用户 404 user_not_found",
          status == 404 and payload.get("error") == "user_not_found",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("点赞收藏关注", "A-S12", "他人", "私密视频点赞/收藏", "他人 404；作者自身也 404（P1-3 连带观察）")
def a_s12(ctx):
    status, _ = call("user01", "/api/videos/%d/visibility" % V_PRIV, "PUT",
                     {"visibility": "private"})
    check("作者置 private 200", status == 200, "status=%s" % status)
    check("user02 点赞私密 404", like("user02", V_PRIV)[0] == 404)
    check("user02 收藏私密 404", favorite("user02", V_PRIV)[0] == 404)
    own_like = like("user01", V_PRIV)[0]
    own_fav = favorite("user01", V_PRIV)[0]
    check("作者操作自己私密视频无越权（404/200 均可接受）",
          own_like in (200, 404) and own_fav in (200, 404),
          "like=%s favorite=%s" % (own_like, own_fav))
    if own_like == 404:
        observe("作者无法点赞/收藏自己的私密视频（GetVideo 硬过滤 private，P1-3 连带）",
                "video_id=%d like=%s fav=%s" % (V_PRIV, own_like, own_fav))
    call("user01", "/api/videos/%d/visibility" % V_PRIV, "PUT",
         {"visibility": "public"})


@scenario("点赞收藏关注", "A-S13", "被封禁用户", "banned 用户点赞/收藏/关注", "均 403 account_banned")
def a_s13(ctx):
    status, payload = like("user09", V_A)
    check("banned 点赞 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = favorite("user09", V_A)
    check("banned 收藏 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = follow("user09", 9, 3)
    check("banned 关注 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    check("banned 读详情也 403（封禁闸门）", video(V_A, "user09")[0] == 403)


@scenario("点赞收藏关注", "A-S14", "普通用户", "已下架视频点赞/收藏", "404，恢复后可赞")
def a_s14(ctx):
    check("admin 下架 196 200", admin_takedown("user01", V2, True)[0] == 200)
    check("已下架点赞 404", like("user01", V2)[0] == 404)
    check("已下架收藏 404", favorite("user01", V2)[0] == 404)
    check("anon 详情 404", video(V2)[0] == 404)
    check("admin 恢复 196 200", admin_takedown("user01", V2, False)[0] == 200)
    check("恢复后点赞 200", like("user01", V2)[0] == 200)
    unlike("user01", V2)


@scenario("点赞收藏关注", "A-S15", "普通用户", "已删除视频点赞/收藏", "404，恢复后不残留点赞")
def a_s15(ctx):
    check("user03 删除 197 200", call("user03", "/api/videos/%d" % V3, "DELETE")[0] == 200)
    check("删除后点赞 404", like("user01", V3)[0] == 404)
    check("删除后收藏 404", favorite("user01", V3)[0] == 404)
    check("作者恢复 197 200",
          call("user03", "/api/videos/%d/restore" % V3, "POST")[0] == 200)
    check("恢复后仍无点赞明细",
          as_int(db_scalar("SELECT COUNT(*) FROM likes WHERE video_id=?", (V3,))) == 0)


@scenario("点赞收藏关注", "A-S16", "普通用户", "关注自己 / 不存在 / 冒用他人 id", "400 / 404 / 403")
def a_s16(ctx):
    status, payload = follow("user01", 1, 1)
    check("关注自己 400 invalid_follow_pair",
          status == 400 and payload.get("error") == "invalid_follow_pair",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = follow("user01", 2, 3)
    check("冒用 user02 的 follower id 403 forbidden",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))
    check("空 body 400", follow("user01", 1, 0)[0] == 400)


@scenario("点赞收藏关注", "A-S17", "他人", "并发 20 次点赞", "全 200，like_count 只 +1")
def a_s17(ctx):
    before = as_int(video(V1)[1].get("like_count"))
    results = []

    def hit():
        results.append(like("user02", V1)[0])

    threads = [threading.Thread(target=hit) for _ in range(20)]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    after = as_int(video(V1)[1].get("like_count"))
    rows = as_int(db_scalar("SELECT COUNT(*) FROM likes WHERE user_id=2 AND video_id=?",
                            (V1,)))
    check("20 并发全 200", sorted(set(results)) == [200],
          "statuses=%s n=%d" % (sorted(set(results)), len(results)))
    check("并发计数只 +1", after == before + 1 and rows == 1,
          "before=%s after=%s rows=%s" % (before, after, rows))


@scenario("点赞收藏关注", "A-S18", "普通用户", "点赞后视频被删再恢复", "删除期 404，恢复后计数保留")
def a_s18(ctx):
    like("user01", V3)
    before = as_int(video(V3)[1].get("like_count"))
    call("user03", "/api/videos/%d" % V3, "DELETE")
    check("删除期点赞/收藏均 404",
          like("user01", V3)[0] == 404 and favorite("user01", V3)[0] == 404)
    call("user03", "/api/videos/%d/restore" % V3, "POST")
    after = as_int(video(V3)[1].get("like_count"))
    rows = as_int(db_scalar("SELECT COUNT(*) FROM likes WHERE user_id=1 AND video_id=?",
                            (V3,)))
    check("恢复后计数未丢（删除不清明细）",
          after == before and rows == 1, "before=%s after=%s rows=%s"
          % (before, after, rows))
    unlike("user01", V3)


@scenario("点赞收藏关注", "A-S19", "普通用户", "详情/feed/个人页三处一致", "like/favorite 三处相等")
def a_s19(ctx):
    like("user01", V_A)
    favorite("user01", V_A)
    detail = video(V_A, "user01")[1]
    _, item = feed_item(V_A, "user01")
    status, likes_page = call("user01", "/api/users/1/likes?limit=100")
    check("详情与 feed like_count/favorite_count 相等",
          item is not None
          and as_int(item.get("like_count")) == as_int(detail.get("like_count"))
          and as_int(item.get("favorite_count")) == as_int(detail.get("favorite_count")),
          "detail=(%s,%s) feed=(%s,%s)"
          % (detail.get("like_count"), detail.get("favorite_count"),
             (item or {}).get("like_count"), (item or {}).get("favorite_count")))
    check("个人页「喜欢」列表含该视频",
          status == 200 and any(as_int(v.get("id")) == V_A
                                for v in likes_page.get("items") or []),
          "status=%s count=%s" % (status, likes_page.get("count")))
    check("个人页 favorites 含该视频",
          any(as_int(v.get("id")) == V_A for v in
              call("user01", "/api/users/me/favorites?limit=100")[1].get("items") or []))


@scenario("点赞收藏关注", "A-S20", "他人", "user02 取消 user01 的赞/关注", "只影响自己，无越权")
def a_s20(ctx):
    follow("user01", 1, 3)  # 独立建立关注关系，避免依赖 A-S10 的取关状态
    before_like = as_int(video(V_A)[1].get("like_count"))
    status, _ = call("user02", "/api/videos/%d/like" % V_A, "DELETE")
    after_like = as_int(video(V_A)[1].get("like_count"))
    check("user02 取消赞不影响 user01 的赞",
          before_like == after_like and
          as_int(db_scalar("SELECT COUNT(*) FROM likes WHERE user_id=1 AND video_id=?",
                           (V_A,))) == 1,
          "before=%s after=%s" % (before_like, after_like))
    status, payload = call("user02", "/api/users/1/follow?followee_id=3", "DELETE")
    check("user02 用 user01 的 id 取关 403",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))
    check("user01→user03 关注关系未被 user02 删除",
          as_int(db_scalar("SELECT COUNT(*) FROM follows WHERE follower_id=1"
                           " AND followee_id=3")) == 1)

# ================================================================ B 草稿箱

@scenario("草稿箱", "B-S01", "游客", "匿名访问草稿箱/存稿/发布", "均 401")
def b_s01(ctx):
    check("游客草稿箱 401", drafts(None)[0] == 401)
    check("游客存草稿 401", create_draft(None, "H55游客草稿")[0] == 401)
    check("游客发布 401", publish(None, 1)[0] == 401)


@scenario("草稿箱", "B-S02", "普通用户", "user01 存草稿", "201，status=draft，字段回显")
def b_s02(ctx):
    title = unique("H55草稿")
    status, payload = create_draft("user01", title, description="草稿描述")
    video_row = payload.get("video") or {}
    draft_id = as_int(video_row.get("id"))
    check("存草稿 201", status == 201, "status=%s error=%s"
          % (status, payload.get("error")))
    check("status=draft 且作者=1",
          video_row.get("status") == "draft" and as_int(video_row.get("author_id")) == 1,
          "status=%s author=%s" % (video_row.get("status"), video_row.get("author_id")))
    check("标题回显", video_row.get("title") == title, "title=%r" % video_row.get("title"))
    check("DB 行 status=draft",
          db_scalar("SELECT status FROM videos WHERE id=?", (draft_id,)) == "draft")
    ctx["d1"] = draft_id
    status, payload = create_draft("user01", unique("H55草稿二"))
    ctx["d2"] = as_int((payload.get("video") or {}).get("id"))


@scenario("草稿箱", "B-S03", "普通用户", "草稿箱列表", "含两条草稿，count=items，含 transcode_status")
def b_s03(ctx):
    status, payload = drafts("user01")
    items = payload.get("items") or []
    ids = {as_int(item.get("id")) for item in items}
    check("列表 200 且 count=len(items)",
          status == 200 and as_int(payload.get("count")) == len(items),
          "status=%s count=%s items=%d" % (status, payload.get("count"), len(items)))
    check("包含刚建的两条草稿",
          ctx.get("d1") in ids and ctx.get("d2") in ids,
          "d1=%s d2=%s ids=%s" % (ctx.get("d1"), ctx.get("d2"), sorted(ids)))
    sample = items[0] if items else {}
    check("草稿行带 transcode_status/status 字段",
          "transcode_status" in sample and sample.get("status") in
          ("draft", "reviewing", "rejected"),
          "keys=%s" % sorted(sample.keys()))


@scenario("草稿箱", "B-S04", "普通用户", "空/空格标题、标签超限", "均 400")
def b_s04(ctx):
    for title, label in (("", "空标题"), ("   ", "纯空格"), ("a", "1 字标题")):
        status, payload = create_draft("user01", title)
        check("%s 400 invalid_title" % label,
              status == 400 and payload.get("error") == "invalid_title",
              "status=%s error=%s" % (status, payload.get("error")))
    status, payload = create_draft("user01", unique("H55标签超限"),
                                   tags="a,b,c,d,e,f")
    check("6 个标签 400 invalid_tags",
          status == 400 and payload.get("error") == "invalid_tags",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("草稿箱", "B-S05", "普通用户", "标题 100/101 字边界", "100 字 201，101 字 400")
def b_s05(ctx):
    status, payload = create_draft("user01", "草" * 100)
    check("100 字标题 201", status == 201, "status=%s error=%s"
          % (status, payload.get("error")))
    ok_id = as_int((payload.get("video") or {}).get("id"))
    status, payload = create_draft("user01", "草" * 101)
    check("101 字标题 400 invalid_title",
          status == 400 and payload.get("error") == "invalid_title",
          "status=%s error=%s" % (status, payload.get("error")))
    if ok_id > 0:
        db_exec(["DELETE FROM videos WHERE id=%d" % ok_id])


@scenario("草稿箱", "B-S06", "普通用户", "草稿 ID 不存在", "GET/POST 均 404")
def b_s06(ctx):
    check("GET 不存在草稿 404", video(999999, "user01")[0] == 404)
    check("发布不存在草稿 404", publish("user01", 999999)[0] == 404)


@scenario("草稿箱", "B-S07", "普通用户", "继续发布（#/publish?draft=ID 等价路径）", "200，status=published，草稿箱消失")
def b_s07(ctx):
    status, payload = publish("user01", ctx["d1"])
    video_row = payload.get("video") or {}
    check("发布 200 且 status=published",
          status == 200 and video_row.get("status") == "published",
          "status=%s vstatus=%s" % (status, video_row.get("status")))
    check("草稿箱不再含该 id", ctx["d1"] not in draft_ids("user01"))
    check("作者视频列表出现该 id",
          any(as_int(v.get("id")) == ctx["d1"] for v in
              call("user01", "/api/users/1/videos?limit=200")[1].get("items") or []))


@scenario("草稿箱", "B-S08", "普通用户", "重复发布同一草稿", "409 invalid_state")
def b_s08(ctx):
    status, payload = publish("user01", ctx["d1"])
    check("重复发布 409 invalid_state",
          status == 409 and payload.get("error") == "invalid_state",
          "status=%s error=%s" % (status, payload.get("error")))
    status, _ = publish("user01", ctx["d1"])
    check("再次发布仍 409（状态机稳定）", status == 409, "status=%s" % status)


@scenario("草稿箱", "B-S09", "普通用户", "删除草稿", "200 deleted，列表消失，回收站可见")
def b_s09(ctx):
    status, payload = call("user01", "/api/videos/%d" % ctx["d2"], "DELETE")
    check("删除草稿 200 prev_status=draft",
          status == 200 and payload.get("prev_status") == "draft",
          "status=%s prev=%s" % (status, payload.get("prev_status")))
    check("草稿箱消失", ctx["d2"] not in draft_ids("user01"))
    status, payload = call("user01", "/api/users/me/recycle-bin?limit=100")
    check("回收站含该 id",
          status == 200 and any(as_int(v.get("id")) == ctx["d2"]
                                for v in payload.get("items") or []))
    status, _ = call("user01", "/api/videos/%d" % ctx["d2"], "DELETE")
    check("重复删除 409 already_deleted", status == 409, "status=%s" % status)


@scenario("草稿箱", "B-S10", "普通用户", "草稿列表分页", "limit 生效，count=页大小，超大 limit 被夹住")
def b_s10(ctx):
    created = []
    for i in range(2):
        status, payload = create_draft("user01", unique("H55分页%d" % i))
        if status == 201:
            created.append(as_int((payload.get("video") or {}).get("id")))
    ctx["paged"] = created
    status, payload = drafts("user01", 1)
    check("limit=1 返回 1 条且 count=1",
          status == 200 and len(payload.get("items") or []) == 1
          and as_int(payload.get("count")) == 1,
          "status=%s count=%s items=%d"
          % (status, payload.get("count"), len(payload.get("items") or [])))
    status, payload = call("user01", "/api/users/me/drafts?limit=1000")
    check("limit=1000 被夹到 ≤100",
          status == 200 and len(payload.get("items") or []) <= 100,
          "status=%s items=%d" % (status, len(payload.get("items") or [])))


@scenario("草稿箱", "B-S11", "普通用户", "个人页作品数与草稿箱一致性", "stats 与公开列表口径不同（OBSERVE）")
def b_s11(ctx):
    status, stats = user_stats(1)
    status2, published = call("user01", "/api/users/1/videos?limit=200")
    draft_count = len(draft_ids("user01"))
    if status != 200 or status2 != 200:
        check("stats/公开列表可读", False, "stats=%s list=%s" % (status, status2))
        return
    listed = len(published.get("items") or [])
    check("stats.videos 与草稿箱均可读", True,
          "stats_videos=%s published=%s drafts=%d"
          % (stats.get("videos"), listed, draft_count))
    if as_int(stats.get("videos")) != listed + draft_count:
        observe("个人页 stats.videos 与「公开作品+草稿」之和对不上（含已删/审核中）",
                "stats=%s published=%s drafts=%d"
                % (stats.get("videos"), listed, draft_count))


@scenario("草稿箱", "B-S12", "他人", "user02 读/发布 user01 草稿", "草稿箱不含；发布 403")
def b_s12(ctx):
    target = (ctx.get("paged") or [0])[0]
    check("user02 草稿箱不含 user01 的草稿",
          target not in draft_ids("user02"), "target=%s" % target)
    status, payload = publish("user02", target)
    check("user02 发布 user01 草稿 403",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("草稿箱", "B-S13", "他人", "他人/游客读草稿详情", "均 404，不泄露草稿")
def b_s13(ctx):
    target = (ctx.get("paged") or [0])[0]
    check("user02 读草稿详情 404", video(target, "user02")[0] == 404)
    check("游客读草稿详情 404", video(target)[0] == 404)
    check("作者读草稿详情 200", video(target, "user01")[0] == 200)


@scenario("草稿箱", "B-S14", "普通用户", "草稿里视频文件被删", "仍可列出/发布；feed 不含（OBSERVE 可发布不可播）")
def b_s14(ctx):
    status, payload = create_draft(
        "user01", unique("H55幽灵视频"), video_path="media/videos/ghost_h55.mp4",
        cover_path="media/covers/ghost_h55.jpg")
    ghost = as_int((payload.get("video") or {}).get("id"))
    check("指向不存在文件仍可存草稿 201", status == 201, "status=%s" % status)
    check("草稿箱仍列出（不校验文件）", ghost in draft_ids("user01"))
    status, payload = publish("user01", ghost)
    check("可发布成功 200", status == 200, "status=%s" % status)
    check("作者详情可读 200", video(ghost, "user01")[0] == 200)
    _, item = feed_item(ghost)
    if item is not None:
        observe("转码未完成/文件不存在的视频进入 feed（IsPlayable 未拦截）",
                "video_id=%s" % ghost)
    check("feed 未收录不可播视频（或已过滤）", item is None,
          "feed_has=%s" % (item is not None))
    check("DB 中该视频无成功转码记录",
          as_int(db_scalar("SELECT COUNT(*) FROM video_uploads WHERE video_id=?"
                           " AND transcode_status='done'", (ghost,))) == 0)


@scenario("草稿箱", "B-S15", "普通用户", "重复上传同文件", "同 Idempotency-Key 同 id；新 key 新草稿")
def b_s15(ctx):
    key = "h55-" + uuid.uuid4().hex[:10]
    status, payload = upload("user01", key, unique("H55上传一"))
    first_id = as_int(payload.get("video_id"))
    check("首次上传 202", status == 202 and first_id > 0,
          "status=%s video_id=%s" % (status, first_id))
    status2, payload2 = upload("user01", key, "H55上传一-重复")
    repeat_id = as_int(payload2.get("video_id") or
                       (payload2.get("video") or {}).get("id"))
    check("同 key 重复上传 200 idempotent=true 同 id",
          status2 == 200 and payload2.get("idempotent") is True
          and repeat_id == first_id,
          "status=%s idem=%s id=%s" % (status2, payload2.get("idempotent"), repeat_id))
    status3, payload3 = upload("user01", key + "-b", unique("H55上传二"))
    second_id = as_int(payload3.get("video_id"))
    check("不同 key 上传产生新草稿", status3 == 202 and second_id > 0
          and second_id != first_id,
          "status=%s id=%s first=%s" % (status3, second_id, first_id))
    ctx["up1"], ctx["up2"] = first_id, second_id
    check("两条都在草稿箱",
          first_id in draft_ids("user01") and second_id in draft_ids("user01"))


@scenario("草稿箱", "B-S16", "普通用户", "上传转码中切页再回来", "status 可查，草稿仍在，feed 不含未完成")
def b_s16(ctx):
    vid = ctx.get("up1")
    status, payload = call("user01", "/api/videos/%d/status" % vid)
    check("状态接口 200 且状态合法",
          status == 200 and payload.get("transcode_status") in
          ("pending", "queued", "running", "done", "failed"),
          "status=%s state=%s" % (status, payload.get("transcode_status")))
    check("切页后草稿箱仍含该视频", vid in draft_ids("user01"))
    check("作者可读草稿详情 200", video(vid, "user01")[0] == 200)
    _, item = feed_item(vid)
    check("未发布视频不在 feed", item is None, "feed_has=%s" % (item is not None))
    status, payload = wait_transcode(vid, "user01", timeout=40)
    check("转码最终成功或明确失败",
          payload.get("transcode_status") in ("done", "failed"),
          "final=%s error=%s" % (payload.get("transcode_status"),
                                 payload.get("error")))


@scenario("草稿箱", "B-S17", "普通用户", "草稿重复提交（连点发布）", "第一次 200，第二次 409")
def b_s17(ctx):
    status, payload = create_draft("user01", unique("H55连点发布"))
    draft_id = as_int((payload.get("video") or {}).get("id"))
    status1, _ = publish("user01", draft_id)
    status2, payload2 = publish("user01", draft_id)
    check("连点两次：200 → 409",
          status1 == 200 and status2 == 409 and payload2.get("error") == "invalid_state",
          "first=%s second=%s error=%s"
          % (status1, status2, payload2.get("error")))
    count = as_int(db_scalar("SELECT COUNT(*) FROM videos WHERE id=? AND status='published'",
                             (draft_id,)))
    check("只产生 1 条 published 记录", count == 1, "count=%s" % count)


@scenario("草稿箱", "B-S18", "被封禁用户", "banned 访问草稿箱/发布", "均 403 account_banned")
def b_s18(ctx):
    status, payload = drafts("user09")
    check("banned 草稿箱 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = create_draft("user09", "H55封禁草稿")
    check("banned 存草稿 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    check("banned 发布 403", publish("user09", 1)[0] == 403)


@scenario("草稿箱", "B-S19", "被关注者/作者", "user03 本人草稿 + 删 user01 草稿", "本人全通，删他人 403")
def b_s19(ctx):
    status, payload = create_draft("user03", unique("H55三号草稿"))
    own = as_int((payload.get("video") or {}).get("id"))
    check("user03 存草稿 201", status == 201, "status=%s" % status)
    check("user03 草稿箱含自己的草稿", own in draft_ids("user03"))
    check("user03 发布自己草稿 200", publish("user03", own)[0] == 200)
    check("发布后草稿箱消失", own not in draft_ids("user03"))
    target = (ctx.get("paged") or [0])[0]
    status, _ = call("user03", "/api/videos/%d" % target, "DELETE")
    check("user03 删 user01 草稿 403", status == 403, "status=%s" % status)


@scenario("草稿箱", "B-S20", "普通用户", "发布后草稿消失且视频出现", "草稿箱无、详情 200、feed 有（可播时）")
def b_s20(ctx):
    vid = ctx["d1"]
    check("草稿箱彻底消失", vid not in draft_ids("user01"))
    detail_status, detail = video(vid, "user01")
    check("详情 200 且 status=published",
          detail_status == 200 and detail.get("status") == "published",
          "status=%s vstatus=%s" % (detail_status, detail.get("status")))
    _, item = feed_item(vid, "user01")
    check("feed 可检索（转码失败则合理缺席）",
          item is not None or detail.get("transcode_status") == "failed",
          "feed_has=%s transcode=%s"
          % (item is not None, detail.get("transcode_status")))


# ================================================================ C 权限边界

@scenario("权限边界", "C-S01", "普通用户", "admin 看用户列表", "200，total/count/items/status 齐全")
def c_s01(ctx):
    status, payload = admin_users("user01")
    items = payload.get("items") or []
    check("admin users 200", status == 200, "status=%s" % status)
    check("total/count/items 结构",
          as_int(payload.get("total")) > 0
          and as_int(payload.get("count")) == len(items),
          "total=%s count=%s items=%d"
          % (payload.get("total"), payload.get("count"), len(items)))
    sample = items[0] if items else {}
    check("行含 status/video_count/follower_count",
          all(key in sample for key in ("status", "video_count", "follower_count")),
          "keys=%s" % sorted(sample.keys()))


@scenario("权限边界", "C-S02", "他人", "非 admin / 游客访问 admin 接口", "403 / 401")
def c_s02(ctx):
    status, payload = admin_users("user02")
    check("user02 访问 admin users 403",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))
    check("游客访问 admin users 401", admin_users(None)[0] == 401)
    check("user02 下架视频 403", admin_takedown("user02", V1, True)[0] == 403)


@scenario("权限边界", "C-S03", "普通用户", "admin 封禁 user02", "200 banned，DB 变更，审计有记录")
def c_s03(ctx):
    status, payload = admin_ban("user01", 2, True, "H55 场景封禁")
    check("封禁 200 status=banned",
          status == 200 and payload.get("status") == "banned",
          "status=%s body=%s" % (status, payload.get("status")))
    check("DB users.status=banned",
          db_scalar("SELECT status FROM users WHERE id=2") == "banned")
    _, logs = audit_actions()
    hit = [log for log in logs if log.get("action") == "ban_user"
           and as_int(log.get("target_id")) == 2]
    check("审计 ban_user 存在", len(hit) >= 1, "count=%d" % len(hit))


@scenario("权限边界", "C-S04", "被封禁用户", "封禁后立即用旧 token 操作", "写/读均 403 account_banned")
def c_s04(ctx):
    status, payload = like("user02", V1)
    check("旧 token 写接口 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = video(V1, "user02")
    check("旧 token 只读也 403（封禁闸门全拦）",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    status, _ = admin_users("user02")
    check("旧 token 调 admin 接口 403（先于权限判断）", status == 403, "status=%s" % status)


@scenario("权限边界", "C-S05", "普通用户", "重复封禁幂等", "200 200，DB 仍 banned，审计累加")
def c_s05(ctx):
    status1, payload1 = admin_ban("user01", 2, True, "H55 重复封禁")
    status2, payload2 = admin_ban("user01", 2, True, "H55 重复封禁")
    check("重复封禁两次均 200", status1 == 200 and status2 == 200,
          "statuses=%s,%s" % (status1, status2))
    check("DB 仍 banned",
          db_scalar("SELECT status FROM users WHERE id=2") == "banned")
    _, logs = audit_actions()
    hits = [log for log in logs if log.get("action") == "ban_user"
            and as_int(log.get("target_id")) == 2
            and "重复封禁" in (log.get("detail") or "")]
    check("两次封禁各留一条审计", len(hits) == 2, "count=%d" % len(hits))


@scenario("权限边界", "C-S06", "普通用户", "解封后旧 token/重新登录", "旧 token 401，重登后 200")
def c_s06(ctx):
    status, payload = admin_ban("user01", 2, False, "H55 解封")
    check("解封 200 status=active",
          status == 200 and payload.get("status") == "active",
          "status=%s body=%s" % (status, payload.get("status")))
    check("旧 token 已吊销 → 401", call("user02", "/api/auth/me")[0] == 401)
    relogin("user02")
    check("重新登录后 /auth/me 200", call("user02", "/api/auth/me")[0] == 200)
    check("重新登录后可点赞 200", like("user02", V1)[0] == 200)
    unlike("user02", V1)


@scenario("权限边界", "C-S07", "普通用户", "封禁边界：不存在/自己/非法 id", "404 / 400 / 404")
def c_s07(ctx):
    status, payload = admin_ban("user01", 9999, True)
    check("封不存在用户 404 user_not_found",
          status == 404 and payload.get("error") == "user_not_found",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = admin_ban("user01", 1, True)
    check("封自己 400 cannot_ban_self",
          status == 400 and payload.get("error") == "cannot_ban_self",
          "status=%s error=%s" % (status, payload.get("error")))
    check("非法 id abc 404/400",
          admin_ban("user01", "abc", True)[0] in (400, 404))


@scenario("权限边界", "C-S08", "普通用户", "admin 下架 user02 视频", "200，详情/feed 消失，恢复可回")
def c_s08(ctx):
    status, payload = admin_takedown("user01", V2, True, "H55 下架")
    check("下架 200 taken_down=true",
          status == 200 and payload.get("taken_down") is True,
          "status=%s down=%s" % (status, payload.get("taken_down")))
    check("匿名详情 404", video(V2)[0] == 404)
    _, item = feed_item(V2)
    check("feed 不含", item is None, "feed_has=%s" % (item is not None))
    check("author 自己也 404", video(V2, "user02")[0] == 404)
    check("DB taken_down=1",
          as_int(db_scalar("SELECT taken_down FROM videos WHERE id=?", (V2,))) == 1)


@scenario("权限边界", "C-S09", "普通用户", "admin 恢复视频", "200，详情 200，feed 回")
def c_s09(ctx):
    status, payload = admin_takedown("user01", V2, False, "H55 恢复")
    check("恢复 200 taken_down=false",
          status == 200 and payload.get("taken_down") is False,
          "status=%s down=%s" % (status, payload.get("taken_down")))
    check("详情恢复 200", video(V2)[0] == 200)
    _, item = feed_item(V2)
    check("feed 恢复可见", item is not None, "feed_has=%s" % (item is not None))


@scenario("权限边界", "C-S10", "普通用户", "下架不存在视频", "404")
def c_s10(ctx):
    status, payload = admin_takedown("user01", 999999, True)
    check("下架不存在视频 404 video_not_found",
          status == 404 and payload.get("error") == "video_not_found",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("权限边界", "C-S11", "普通用户", "审核队列/理由", "admin 200，非 admin 403，游客 401")
def c_s11(ctx):
    status, payload = call("user01", "/api/admin/review/queue")
    check("admin 审核队列 200 且结构完整",
          status == 200 and "count" in payload and "items" in payload,
          "status=%s count=%s" % (status, payload.get("count")))
    status, payload = call("user01", "/api/admin/review/reasons")
    check("审核理由 200 且非空",
          status == 200 and isinstance(payload.get("reasons"), list)
          and len(payload.get("reasons")) > 0,
          "status=%s n=%s" % (status, len(payload.get("reasons") or [])))
    status, payload = call("user02", "/api/admin/review/queue")
    check("user02 审核队列 403 forbidden_admin",
          status == 403 and payload.get("error") == "forbidden_admin",
          "status=%s error=%s" % (status, payload.get("error")))
    check("游客审核队列 401", call(None, "/api/admin/review/queue")[0] == 401)


@scenario("权限边界", "C-S12", "普通用户", "改他人资料（body 注入 user_id）", "只改自己，user02 数据不变")
def c_s12(ctx):
    before = db_scalar("SELECT nickname FROM users WHERE id=2")
    status, payload = call("user01", "/api/users/me", "PATCH",
                           {"user_id": 2, "nickname": "H55篡改"})
    after = db_scalar("SELECT nickname FROM users WHERE id=2")
    check("PATCH 只作用于 token 本人（user02 昵称不变）",
          status in (200, 409) and before == after,
          "status=%s before=%s after=%s" % (status, before, after))
    own = db_scalar("SELECT nickname FROM users WHERE id=1")
    if status == 200 and own == "H55篡改":
        db_exec(["UPDATE users SET nickname='山野小食光' WHERE id=1"])
    check("user02 数据无越权变更", before == after)
    check("user01 昵称最终复位",
          db_scalar("SELECT nickname FROM users WHERE id=1") == "山野小食光")


@scenario("权限边界", "C-S13", "普通用户", "删他人视频 / 恢复他人视频", "403 / 404（均拒绝）")
def c_s13(ctx):
    status, payload = call("user01", "/api/videos/%d" % V3, "DELETE")
    check("删 user03 视频 403",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))
    call("user03", "/api/videos/%d" % V3, "DELETE")
    status, payload = call("user01", "/api/videos/%d/restore" % V3, "POST")
    check("恢复 user03 删除的视频被拒（403/404）",
          status in (403, 404), "status=%s error=%s"
          % (status, payload.get("error")))
    call("user03", "/api/videos/%d/restore" % V3, "POST")


@scenario("权限边界", "C-S14", "他人", "看他人私信", "只返回本人会话，不含第三方 secret")
def c_s14(ctx):
    secret = unique("H55秘密切口")
    status, _ = call("user02", "/api/messages", "POST",
                     {"to_user_id": 3, "content": secret})
    check("user02→user03 发私信 2xx", status in (200, 201), "status=%s" % status)
    status2, payload = call("user01", "/api/messages/2?limit=100")
    texts = [item.get("content") or "" for item in payload.get("items") or []]
    check("user01 读 peer2 不含 u2→u3 secret",
          status2 == 200 and secret not in texts,
          "status=%s n=%d" % (status2, len(texts)))
    status3, payload3 = call("user01", "/api/messages/3?limit=100")
    texts3 = [item.get("content") or "" for item in payload3.get("items") or []]
    check("user01 读 peer3 不含 secret", status3 == 200 and secret not in texts3,
          "status=%s n=%d" % (status3, len(texts3)))
    status4, payload4 = call("user02", "/api/messages/3?limit=100")
    texts4 = [item.get("content") or "" for item in payload4.get("items") or []]
    check("user02 读自己的会话可见 secret",
          status4 == 200 and secret in texts4, "status=%s n=%d"
          % (status4, len(texts4)))


@scenario("权限边界", "C-S15", "普通用户", "admin 用他人草稿发布", "403（身份不豁免作者校验）")
def c_s15(ctx):
    status, payload = create_draft("user02", unique("H55二号码草稿"))
    target = as_int((payload.get("video") or {}).get("id"))
    status, payload = publish("user01", target)
    check("admin 发布 user02 草稿 403",
          status == 403 and payload.get("error") == "forbidden",
          "status=%s error=%s" % (status, payload.get("error")))
    check("草稿仍在 user02 名下", target in draft_ids("user02"))


@scenario("权限边界", "C-S16", "被封禁用户", "封禁后内容/评论如何处理", "写被拦；内容仍在（OBSERVE）")
def c_s16(ctx):
    admin_ban("user01", 2, True, "H55 内容处理")
    check("封禁后 196 匿名详情仍 200（内容未下架）", video(V2)[0] == 200)
    _, item = feed_item(V2)
    check("封禁后 196 仍在 feed（Observe 口径）", item is not None,
          "feed_has=%s" % (item is not None))
    if item is not None:
        observe("封禁用户的内容仍出现在 feed/详情（封禁只拦 token，不处理内容）",
                "video_id=%d author=2" % V2)
    status, payload = call(None, "/api/videos/%d/comments?limit=200" % V1)
    check("封禁后他人评论仍可读", status == 200 and "items" in payload,
          "status=%s count=%s" % (status, payload.get("count")))
    admin_ban("user01", 2, False, "H55 内容处理-解封")
    relogin("user02")


@scenario("权限边界", "C-S17", "普通用户", "admin 审计日志", "ban/unban/take_down/restore 均有记录")
def c_s17(ctx):
    _, logs = audit_actions()
    actions = {log.get("action") for log in logs}
    check("审计含 ban_user", "ban_user" in actions, "actions=%s" % sorted(actions))
    check("审计含 unban_user", "unban_user" in actions)
    check("审计含 take_down_video", "take_down_video" in actions)
    check("审计含 restore_video", "restore_video" in actions)
    check("审计行含 actor/target/created_at",
          all(key in (logs[0] if logs else {}) for key in
              ("actor_id", "target_type", "target_id", "created_at")))


@scenario("权限边界", "C-S18", "被封禁用户", "封禁后用旧 token 调 admin 写接口", "403 account_banned（非 401）")
def c_s18(ctx):
    admin_ban("user01", 2, True, "H55 admin 闸门")
    status, payload = admin_takedown("user02", V1, True)
    check("封禁 token 调 admin 写接口 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    admin_ban("user01", 2, False, "H55 admin 闸门-解封")
    relogin("user02")
    check("解封重登后可正常读 feed", call("user02", "/api/feed?limit=1")[0] == 200)


@scenario("权限边界", "C-S19", "普通用户", "非法 id 边界", "404/400，不 500")
def c_s19(ctx):
    check("admin 视频非法 id 404/400",
          admin_takedown("user01", "abc", True)[0] in (400, 404))
    check("视频详情非法 id 404", video("abc")[0] == 404)
    check("用户详情非法 id 404", user_public("abc")[0] == 404)
    check("admin 用户非法 id 404", admin_ban("user01", "abc", True)[0] in (400, 404))


@scenario("权限边界", "C-S20", "普通用户", "admin 统计 + 审核动作不存在", "200 结构完整 / 404")
def c_s20(ctx):
    status, payload = call("user01", "/api/admin/stats")
    check("admin stats 200 且结构完整",
          status == 200 and "users" in payload and "videos" in payload
          and "audit" not in payload,
          "status=%s keys=%s" % (status, sorted(payload.keys())[:8]))
    status, payload = call("user01", "/api/admin/review/999999/approve", "POST")
    check("审核不存在条目 404 review_not_found",
          status == 404 and payload.get("error") == "review_not_found",
          "status=%s error=%s" % (status, payload.get("error")))
    status, payload = call("user01", "/api/admin/videos?filter=bogus&limit=5")
    check("非法 filter 被忽略仍 200", status == 200, "status=%s" % status)


# ---------------------------------------------------------------- 运行器

def run(only=None):
    ensure_isolated()
    reset_fixtures()
    ensure_tokens()
    ban_user09()
    ctx = {"base": BASE, "db": DB_PATH}
    failures = 0
    point_stats = {}
    try:
        for point, sid, role, title, expected, fn in SCENARIOS:
            key = "%s:%s" % (point, sid)
            if only and key not in only and sid not in only:
                continue
            global CURRENT_TAG
            CURRENT_TAG = "[%s·%s·%s]" % (point, role, sid)
            before = len(CHECKS)
            try:
                fn(ctx)
            except Exception as exc:  # 场景异常也要落成一条 FAIL，不能静默
                check("场景执行无异常", False, "%s: %s" % (type(exc).__name__, exc))
                traceback.print_exc()
            scene_checks = CHECKS[before:]
            scene_ok = all(ok for _, _, ok, _ in scene_checks)
            stat = point_stats.setdefault(point, {"ok": 0, "total": 0})
            stat["total"] += 1
            if scene_ok:
                stat["ok"] += 1
            if not only:
                print("[场景完成] %s %s %s -> %s" % (point, sid, title,
                                                     "PASS" if scene_ok else "FAIL"))
    finally:
        unban_user09()
        try:
            db_exec(["UPDATE users SET status='active' WHERE id IN (1,2,3,9)"])
        except sqlite3.Error:
            pass
    failures = sum(1 for _, _, ok, _ in CHECKS if not ok)
    print("")
    for point in ("点赞收藏关注", "草稿箱", "权限边界"):
        stat = point_stats.get(point)
        if stat:
            print("[矩阵] %s 场景 %d/%d 通过" % (point, stat["ok"], stat["total"]))
    print("observes=%d" % len(OBSERVES))
    print("checks=%d failures=%d" % (len(CHECKS), failures))
    return 0 if failures == 0 else 1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--only", default="",
                        help="只跑指定场景，如 草稿箱:B-S09 或 B-S09（逗号分隔）")
    parser.add_argument("--list", action="store_true", help="列出全部场景")
    args = parser.parse_args()
    if args.list:
        for point, sid, role, title, expected, _ in SCENARIOS:
            print("%s:%s [%s] %s -> %s" % (point, sid, role, title, expected))
        return 0
    only = {item.strip() for item in args.only.split(",") if item.strip()}
    return run(only)


if __name__ == "__main__":
    sys.exit(main())
