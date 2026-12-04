#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""H53 多用户 × 多场景轰炸：3 个核心功能点 × 每点 20 场景 × 5 种用户状态。

功能点：
  A. 评论 + 回复 + @ 提及（20 场景）
  B. 合集（20 场景）
  C. 弹幕 + @ 提及（20 场景）

5 种用户状态（每条 check 都带「用户状态 + 场景」标签）：
  游客      无 token（只读、越权探测）
  user01    普通用户（正主：作者/评论者）
  user02    他人（越权访问 user01 的资源）
  user03    作者本人/被关注者（评论/回复/被 @ 的一方）
  user09    被封禁用户（只在隔离实例 30196 的副本 DB 里置 status=banned）

用法：
  BASE=http://127.0.0.1:30196 DOUYIN_DB=/var/tmp/douyin-h53/data/douyin.db \
    python3 user/modules/app/douyin/scripts/verify_multi_user_20_scenarios.py
  # 只跑某点/某场景（变异用）：
  ... verify_multi_user_20_scenarios.py --only 合集:S17
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
安全：DOUYIN_DB 必须指向 /var/tmp 下的隔离副本，否则拒绝运行（禁止封生产用户）。
"""
import argparse
import json
import os
import sqlite3
import sys
import time
import traceback
import urllib.error
import urllib.request

try:
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
except Exception:
    pass

BASE = os.environ.get("BASE", "http://127.0.0.1:30196").rstrip("/")
DB_PATH = os.environ.get("DOUYIN_DB", "/var/tmp/douyin-h53/data/douyin.db")
PASSWORD = "Passw0rd!"
WORK = os.path.dirname(os.path.dirname(os.path.abspath(DB_PATH)))
TOKEN_CACHE = os.path.join(WORK, "h53_tokens.json")

# 固定 seed 资源（脚本启动时校验并复位状态，保证 20 场景可重复）
V3 = 225      # user03 的 public/published 视频（评论/弹幕主场景，时长 15000ms）
V1 = 195      # user01 的 public/published 视频（合集主场景）
V_PRIV = 223  # user01 的视频，脚本置 private（他人不可见）
V_DEL = 1     # user01 的 deleted 视频（已删除）

ROLES = {"user01": "user01", "user02": "user02", "user03": "user03", "user09": "user09"}
ROLE_XFF = {  # 仅用于隔离登录限流桶（5 次/分钟/IP），不参与任何业务断言
    "user01": "10.53.0.1",
    "user02": "10.53.0.2",
    "user03": "10.53.0.3",
    "user09": "10.53.0.9",
}
TOKENS = {}
CHECKS = []       # [(tag, name, ok, detail)]
OBSERVES = []     # [(tag, name, detail)] 只记录不判失败（用于登记 P1/P2 缺口）
CURRENT_TAG = "[?]"
SCENARIOS = []


# ---------------------------------------------------------------- HTTP / 断言

def api(path, method="GET", body=None, token="", xff=""):
    headers = {"Accept": "application/json"}
    data = None
    if body is not None:
        data = json.dumps(body, ensure_ascii=False).encode("utf-8")
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = "Bearer " + token
    if xff:
        headers["X-Forwarded-For"] = xff
    request = urllib.request.Request(BASE + path, data=data, headers=headers,
                                     method=method)
    try:
        with urllib.request.urlopen(request, timeout=15) as response:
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
    """role=None 表示游客；否则带该角色 token 与固定 XFF。"""
    token = TOKENS.get(role, "") if role else ""
    xff = ROLE_XFF.get(role, "") if role else ""
    if role and not token:
        raise RuntimeError("角色 %s 未登录" % role)
    return api(path, method, body, token, xff)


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


def ensure_isolated():
    if "/var/tmp/" not in os.path.abspath(DB_PATH):
        sys.exit("拒绝运行：DOUYIN_DB=%s 不在 /var/tmp 隔离副本内（禁止封生产用户）"
                 % DB_PATH)
    status, payload = api("/healthz")
    if status != 200:
        sys.exit("实例不可达 %s healthz=%s" % (BASE, status))


def reset_fixtures():
    """只动隔离副本：复位视频可见性、空格昵称、user09 先 active 以便登录。"""
    conn = db_connect()
    try:
        for vid in (V1, V3):
            row = conn.execute("SELECT id FROM videos WHERE id=?", (vid,)).fetchone()
            if not row:
                sys.exit("种子视频缺失 id=%d" % vid)
            conn.execute("UPDATE videos SET status='published', visibility='public',"
                         " taken_down=0 WHERE id=?", (vid,))
        conn.execute("UPDATE videos SET visibility='private' WHERE id=?", (V_PRIV,))
        conn.execute("UPDATE videos SET status='deleted' WHERE id=?", (V_DEL,))
        conn.execute("UPDATE users SET nickname=? WHERE id=12", ("带 空格昵称",))
        # 互动类通知 300s 内按 (receiver,type,actor,video) 合并；隔离副本每轮清空，
        # 保证「新增通知」差量断言确定（生产库不会执行到这里，见 ensure_isolated）。
        conn.execute("DELETE FROM notifications")
        conn.execute("UPDATE users SET status='active' WHERE id=9")
        conn.commit()
    finally:
        conn.close()


def load_cache():
    try:
        with open(TOKEN_CACHE, "r", encoding="utf-8") as fh:
            data = json.load(fh)
        return data.get(BASE, {})
    except (OSError, ValueError):
        return {}


def save_cache(tokens):
    try:
        try:
            with open(TOKEN_CACHE, "r", encoding="utf-8") as fh:
                data = json.load(fh)
        except (OSError, ValueError):
            data = {}
        data[BASE] = tokens
        with open(TOKEN_CACHE, "w", encoding="utf-8") as fh:
            json.dump(data, fh)
    except OSError as exc:
        print("WARN token 缓存写入失败: %s" % exc)


def ensure_tokens():
    cache = load_cache()
    changed = False
    for role, account in ROLES.items():
        token = cache.get(role, "")
        if token:
            status, _ = api("/api/auth/me", token=token, xff=ROLE_XFF[role])
            if status == 200:
                TOKENS[role] = token
                continue
        status, payload = api("/api/auth/login", "POST",
                              {"account": account, "password": PASSWORD},
                              xff=ROLE_XFF[role])
        if status != 200 or not payload.get("token"):
            raise RuntimeError("登录 %s 失败 status=%s payload=%s"
                               % (account, status, payload))
        TOKENS[role] = payload["token"]
        cache[role] = payload["token"]
        changed = True
    if changed:
        save_cache(cache)


def ban_user09():
    conn = db_connect()
    try:
        conn.execute("UPDATE users SET status='banned' WHERE id=9")
        conn.commit()
    finally:
        conn.close()
    status, payload = call("user09", "/api/auth/me")
    if status != 403:
        raise RuntimeError("封禁闸门未生效：user09 /api/auth/me -> %s %s"
                           % (status, payload))


def unban_user09():
    try:
        conn = db_connect()
        conn.execute("UPDATE users SET status='active' WHERE id=9")
        conn.commit()
        conn.close()
    except sqlite3.Error:
        pass


# ---------------------------------------------------------------- 业务辅助

def video_detail(vid, role=None):
    return call(role, "/api/videos/%d" % vid)


def comment_count(vid, role=None):
    status, payload = video_detail(vid, role)
    if status != 200:
        return -1
    return as_int(payload.get("comment_count"))


def comment_list(vid, role=None, limit=200):
    return call(role, "/api/videos/%d/comments?limit=%d" % (vid, limit))


def author_video_count(author_id, vid):
    status, payload = call(None, "/api/users/%d/videos" % author_id)
    if status != 200:
        return -1
    for item in payload.get("items") or []:
        if as_int(item.get("id")) == vid:
            return as_int(item.get("comment_count"))
    return -1


def notifications(role, limit=200):
    status, payload = call(role, "/api/notifications?limit=%d" % limit)
    items = payload.get("items") if isinstance(payload, dict) else None
    return status, (items or [])


def notif_ids(role):
    status, items = notifications(role)
    if status != 200:
        return set()
    return {as_int(item.get("id")) for item in items}


def new_notifs(role, before_ids, contains="", type_=None, danmaku_id=None):
    status, items = notifications(role)
    found = []
    for item in items:
        if as_int(item.get("id")) in before_ids:
            continue
        if contains and contains not in (item.get("content") or ""):
            continue
        if type_ is not None and item.get("type") != type_:
            continue
        if danmaku_id is not None and as_int(item.get("danmaku_id")) != danmaku_id:
            continue
        found.append(item)
    return found


def create_collection(role, title, description=""):
    return call(role, "/api/collections", "POST",
                {"title": title, "description": description})


def coll_detail(cid, role=None):
    return call(role, "/api/collections/%d" % cid)


def coll_video_count(cid, role=None):
    status, payload = coll_detail(cid, role)
    if status != 200:
        return -1
    collection = payload.get("collection") or {}
    return as_int(collection.get("video_count"))


def coll_count_field(cid, role=None):
    status, payload = coll_detail(cid, role)
    if status != 200:
        return -1
    return as_int(payload.get("count"))


def add_video_to_coll(role, cid, vid):
    return call(role, "/api/collections/%d/videos" % cid, "POST", {"video_id": vid})


def post_comment(role, vid, content, parent_id=0):
    body = {"content": content}
    if parent_id:
        body["parent_id"] = parent_id
    return call(role, "/api/videos/%d/comments" % vid, "POST", body)


def post_danmaku(role, vid, content, time_ms=1000, color="#ffffff"):
    return call(role, "/api/videos/%d/danmaku" % vid, "POST",
                {"content": content, "time_ms": time_ms, "color": color})


def unique(prefix):
    return "%s-%s" % (prefix, time.strftime("%H%M%S") + ("%03d" % (int(time.time() * 1000) % 1000)))


# ================================================================ A 评论 + 回复 + @

@scenario("评论", "S01", "游客", "匿名读取评论列表", "200，count/items 可解析")
def comment_s01(ctx):
    status, payload = comment_list(V3)
    check("匿名 GET 评论 200", status == 200, "status=%s" % status)
    check("count 与 items 结构完整",
          isinstance(payload.get("items"), list) and as_int(payload.get("count")) >= 0
          and as_int(payload.get("count")) == len(payload.get("items") or []),
          "count=%s items=%d" % (payload.get("count"), len(payload.get("items") or [])))


@scenario("评论", "S02", "游客", "匿名发评论", "401 unauthorized")
def comment_s02(ctx):
    status, payload = post_comment(None, V3, unique("H53游客评论"))
    check("匿名 POST 评论 401", status == 401, "status=%s error=%s"
          % (status, payload.get("error")))


@scenario("评论", "S03", "普通用户", "user01 发一级评论", "201，评论数 +1")
def comment_s03(ctx):
    before = comment_count(V3)
    content = unique("H53一级评论")
    status, payload = post_comment("user01", V3, content)
    comment = payload.get("comment") or {}
    cid = as_int(comment.get("id"))
    check("提交一级评论 201", status == 201 and as_int(payload.get("comment_count")) == before + 1,
          "status=%s comment_id=%s comment_count=%s" % (status, cid, payload.get("comment_count")))
    check("评论内容/作者回显正确",
          comment.get("content") == content and as_int(comment.get("user_id")) == 1,
          "user_id=%s content=%r" % (comment.get("user_id"), comment.get("content")))
    ctx["comment_s03"] = cid
    ctx["count_after_s03"] = before + 1


@scenario("评论", "S04", "普通用户", "回复 user03 的评论", "201，user03 收 reply 通知")
def comment_s04(ctx):
    status, payload = post_comment("user03", V3, unique("H53被回复评论"))
    parent_id = as_int((payload.get("comment") or {}).get("id"))
    check("构造被回复评论 201", status == 201 and parent_id > 0,
          "status=%s parent_id=%s" % (status, parent_id))
    before = notif_ids("user03")
    status, payload = post_comment("user01", V3, unique("H53回复内容"), parent_id)
    comment = payload.get("comment") or {}
    check("回复提交 201 且 parent_id 正确",
          status == 201 and as_int(comment.get("parent_id")) == parent_id,
          "status=%s parent_id=%s" % (status, comment.get("parent_id")))
    # reply 通知正文是「昵称 回复了你的评论」，不含评论内容，只能按类型/视频/发起人过滤
    hits = [n for n in new_notifs("user03", before, "", "reply")
            if as_int(n.get("video_id")) == V3 and as_int(n.get("actor_id")) == 1]
    check("被回复者收到 1 条 reply 通知", len(hits) == 1,
          "count=%d" % len(hits))


@scenario("评论", "S05", "普通用户", "正文 @中文昵称", "201，被@者收 mention")
def comment_s05(ctx):
    before = notif_ids("user03")
    content = "@橘猫日记 " + unique("H53中文提及")
    status, payload = post_comment("user01", V3, content)
    check("@中文昵称 评论 201", status == 201, "status=%s error=%s"
          % (status, payload.get("error")))
    hits = new_notifs("user03", before, "H53中文提及", "mention")
    check("@有效昵称精确产生 1 条 mention", len(hits) == 1,
          "count=%d" % len(hits))
    item = hits[0] if hits else {}
    check("mention 指向本视频/发起人",
          as_int(item.get("video_id")) == V3 and as_int(item.get("actor_id")) == 1,
          "video_id=%s actor_id=%s" % (item.get("video_id"), item.get("actor_id")))
    check("评论 mention 不带 danmaku_id 字段", "danmaku_id" not in item,
          "keys=%s" % sorted(item.keys()))


@scenario("评论", "S06", "普通用户", "@ 不存在的昵称", "201，不产生通知")
def comment_s06(ctx):
    before = notif_ids("user03")
    content = "@zzz查无此人H53 " + unique("H53无效提及")
    status, payload = post_comment("user01", V3, content)
    check("@无效昵称 评论仍 201", status == 201, "status=%s" % status)
    check("无昵称匹配时不产生 mention",
          not new_notifs("user03", before, "", "mention") and
          not new_notifs("user01", set(), "H53无效提及", "mention"),
          "user03_new=%d" % len(new_notifs("user03", before)))


@scenario("评论", "S07", "普通用户", "@ 自己", "201，不给自己通知")
def comment_s07(ctx):
    before = notif_ids("user01")
    content = "@山野小食光 " + unique("H53自提及")
    status, payload = post_comment("user01", V3, content)
    check("@自己 评论 201", status == 201, "status=%s" % status)
    check("自己 @ 自己不产生 mention",
          not new_notifs("user01", before, "H53自提及", "mention"),
          "new=%d" % len(new_notifs("user01", before)))


@scenario("评论", "S08", "普通用户", "空内容 / 纯空格", "400 invalid_content")
def comment_s08(ctx):
    for label, content in (("空字符串", ""), ("纯空格", "   ")):
        status, payload = post_comment("user01", V3, content)
        check("%s 拒绝 400 invalid_content" % label,
              status == 400 and payload.get("error") == "invalid_content",
              "status=%s error=%s" % (status, payload.get("error")))


@scenario("评论", "S09", "普通用户", "50 字评论", "201")
def comment_s09(ctx):
    prefix = unique("H53五十")
    content = prefix + "评" * (50 - len(prefix))
    status, payload = post_comment("user01", V3, content)
    check("50 字边界 201", status == 201 and len(content) == 50,
          "status=%s len=%d error=%s" % (status, len(content), payload.get("error")))


@scenario("评论", "S10", "普通用户", "200 字评论", "201")
def comment_s10(ctx):
    prefix = unique("H53二百")
    content = prefix + "评" * (200 - len(prefix))
    status, payload = post_comment("user01", V3, content)
    check("200 字边界 201", status == 201 and len(content) == 200,
          "status=%s len=%d error=%s" % (status, len(content), payload.get("error")))


@scenario("评论", "S11", "普通用户", "201 字评论", "400 invalid_content")
def comment_s11(ctx):
    status, payload = post_comment("user01", V3, "评" * 201)
    check("201 字超长 400", status == 400 and payload.get("error") == "invalid_content",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("评论", "S12", "普通用户", "纯 emoji", "201，内容原样")
def comment_s12(ctx):
    pool = ["😀", "🎉", "🔥", "🌈", "🍀", "🌟", "🎵", "🐱"]
    shift = int(time.time()) % len(pool)
    content = "".join(pool[(i + shift) % len(pool)] for i in range(20))
    status, payload = post_comment("user01", V3, content)
    got = (payload.get("comment") or {}).get("content")
    check("20 个 emoji 201 且原样", status == 201 and got == content,
          "status=%s len=%d" % (status, len(got or "")))


@scenario("评论", "S13", "普通用户", "含 <script> 特殊字符", "201，JSON 原样转义")
def comment_s13(ctx):
    content = "<script>alert('h53-%s')</script>" % unique("x")
    status, payload = post_comment("user01", V3, content)
    got = (payload.get("comment") or {}).get("content")
    check("<script> 评论 201 且内容原样", status == 201 and got == content,
          "status=%s content=%r" % (status, got))


@scenario("评论", "S14", "普通用户", "含换行", "201，换行保留")
def comment_s14(ctx):
    content = "第一行H53-%s\n第二行H53" % unique("x")
    status, payload = post_comment("user01", V3, content)
    got = (payload.get("comment") or {}).get("content")
    check("换行评论 201 且换行保留", status == 201 and got == content,
          "status=%s content=%r" % (status, got))


@scenario("评论", "S15", "普通用户", "@ 带空格昵称", "201，被@者收 mention")
def comment_s15(ctx):
    marker = unique("H53空格昵称")
    before = db_scalar("SELECT COALESCE(MAX(id),0) FROM notifications WHERE user_id=12")
    status, payload = post_comment("user01", V3, "@带 空格昵称 " + marker)
    check("@带空格昵称 评论 201", status == 201, "status=%s" % status)
    count = db_scalar("SELECT COUNT(*) FROM notifications WHERE user_id=12"
                      " AND type='mention' AND content LIKE ? AND id > ?",
                      ("%" + marker + "%", as_int(before, 0)))
    check("带空格昵称收到 1 条 mention（DB 级）", as_int(count) == 1,
          "count=%s before_max=%s" % (count, before))


@scenario("评论", "S16", "他人", "删我的评论 / 删不存在评论", "均被拒（403/404）")
def comment_s16(ctx):
    target = ctx.get("comment_s03") or 0
    status, payload = call("user02", "/api/comments/%d" % target, "DELETE")
    check("他人删我评论未被允许（403/404）", status in (403, 404),
          "status=%s error=%s" % (status, payload.get("error")))
    if status == 404 and payload.get("error") == "not_found":
        observe("评论删除 API 未注册（P1 缺口）：DELETE /api/comments/:id -> 404 not_found",
                "path=%s" % payload.get("path"))
    status2, payload2 = call("user01", "/api/comments/999999999", "DELETE")
    check("删除不存在评论 404", status2 == 404,
          "status=%s error=%s" % (status2, payload2.get("error")))
    # 越权失败后再确认原评论仍在
    status3, payload3 = comment_list(V3)
    ids = {as_int(item.get("id")) for item in (payload3.get("items") or [])}
    check("越权删除后原评论仍存在", target in ids, "target=%s" % target)


@scenario("评论", "S17", "他人", "评论私密视频", "404 video_not_found")
def comment_s17(ctx):
    status, payload = post_comment("user02", V_PRIV, unique("H53评论私密"))
    check("他人评论私密视频 404", status == 404 and payload.get("error") == "video_not_found",
          "status=%s error=%s" % (status, payload.get("error")))
    status_g, payload_g = post_comment(None, V_PRIV, unique("H53游客私密"))
    # 写接口先鉴权：匿名一律 401，拿到身份后才轮到可见性 404
    check("游客评论私密视频 401（鉴权先于可见性）",
          status_g == 401 and payload_g.get("error") == "unauthorized",
          "status=%s error=%s" % (status_g, payload_g.get("error")))
    status_a, payload_a = post_comment("user01", V_PRIV, unique("H53作者私密"))
    # H56 P1-3：GetVideoForViewer 放行 owner 的 private，作者可评论自己的私密视频。
    check("作者评论自己私密视频 201", status_a == 201,
          "status=%s error=%s" % (status_a, payload_a.get("error")))


@scenario("评论", "S18", "他人", "评论已删除的视频", "404 video_not_found")
def comment_s18(ctx):
    status, payload = post_comment("user02", V_DEL, unique("H53评论已删"))
    check("他人评论已删视频 404", status == 404 and payload.get("error") == "video_not_found",
          "status=%s error=%s" % (status, payload.get("error")))
    before = as_int(db_scalar("SELECT comment_count FROM videos WHERE id=?", (V_DEL,)))
    status_a, payload_a = post_comment("user01", V_DEL, unique("H53作者已删"))
    after = as_int(db_scalar("SELECT comment_count FROM videos WHERE id=?", (V_DEL,)))
    # H56 P1-2：写入口先判 status，已删视频对作者也 404，且不抬高计数。
    check("作者评论已删视频 404 且计数不变",
          status_a == 404 and payload_a.get("error") == "video_not_found"
          and before == after,
          "status=%s error=%s count=%s->%s"
          % (status_a, payload_a.get("error"), before, after))


@scenario("评论", "S19", "被封禁用户", "封禁用户发评论", "403 account_banned")
def comment_s19(ctx):
    status, payload = post_comment("user09", V3, unique("H53封禁评论"))
    check("封禁用户发评论 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    status_l, payload_l = api("/api/auth/login", "POST",
                              {"account": "user09", "password": PASSWORD},
                              xff="10.53.0.99")
    check("封禁用户重新登录 403", status_l == 403, "status=%s" % status_l)
    status_v, _ = call("user09", "/api/videos/%d/comments" % V3)
    check("封禁用户带旧 token 读也 403（闸门全拦）", status_v == 403,
          "status=%s" % status_v)
    # @被封禁用户：写入侧仍会产生一条收件人不可达的死信通知
    marker = unique("H53提及封禁")
    before = db_scalar("SELECT COALESCE(MAX(id),0) FROM notifications WHERE user_id=9")
    status_m, _ = post_comment("user01", V3, "@胶片放映厅 " + marker)
    count = as_int(db_scalar(
        "SELECT COUNT(*) FROM notifications WHERE user_id=9 AND type='mention'"
        " AND content LIKE ? AND id > ?", ("%" + marker + "%", as_int(before, 0))), 0)
    observe("@封禁用户仍产生 mention 通知（P2 死信）：status=%s count=%d"
            % (status_m, count), "user09 无法读取通知")


@scenario("评论", "S20", "普通用户", "连点 5 次 + 计数一致", "仅 1 条，三处计数一致")
def comment_s20(ctx):
    d0 = comment_count(V3)
    _, payload = comment_list(V3)
    l0 = as_int(payload.get("count"))
    a0 = author_video_count(3, V3)
    content = unique("H53连点")
    last = None
    for _ in range(5):
        last = post_comment("user01", V3, content)
    status, payload = last
    check("连点 5 次最终为去重响应（200 deduplicated）",
          status == 200 and payload.get("deduplicated") is True,
          "status=%s deduplicated=%s" % (status, payload.get("deduplicated")))
    d1 = comment_count(V3)
    _, payload = comment_list(V3)
    l1 = as_int(payload.get("count"))
    a1 = author_video_count(3, V3)
    check("连点只新增 1 条评论", d1 == d0 + 1 and l1 == l0 + 1,
          "detail %s->%s list %s->%s" % (d0, d1, l0, l1))
    check("详情/列表/作者视频三处计数一致（刷新前后）",
          d1 == l1 == a1 and d1 == comment_count(V3),
          "detail=%s list=%s author_list=%s" % (d1, l1, a1))


# ================================================================ B 合集

@scenario("合集", "S01", "游客", "匿名读他人合集列表", "200，count/items 可解析")
def coll_s01(ctx):
    status, payload = call(None, "/api/collections?user_id=1")
    check("匿名读 user01 合集列表 200", status == 200, "status=%s" % status)
    check("合集列表 count 与 items 一致",
          as_int(payload.get("count")) == len(payload.get("items") or []),
          "count=%s items=%d" % (payload.get("count"), len(payload.get("items") or [])))


@scenario("合集", "S02", "游客", "匿名建合集", "401 unauthorized")
def coll_s02(ctx):
    status, payload = create_collection(None, unique("H53游客合集"))
    check("匿名建合集 401", status == 401, "status=%s" % status)


@scenario("合集", "S03", "普通用户", "建合集", "201，字段回显")
def coll_s03(ctx):
    title = unique("H53合集")
    status, payload = create_collection("user01", title, "H53 正常创建")
    coll = payload.get("collection") or {}
    cid = as_int(coll.get("id"))
    check("建合集 201 且字段回显",
          status == 201 and as_int(coll.get("user_id")) == 1 and
          coll.get("title") == title and as_int(coll.get("video_count")) == 0,
          "status=%s id=%s video_count=%s" % (status, cid, coll.get("video_count")))
    ctx["coll_s03"] = cid


@scenario("合集", "S04", "普通用户", "往合集加视频", "200 added=true，count=1")
def coll_s04(ctx):
    cid = ctx.get("coll_s03")
    status, payload = add_video_to_coll("user01", cid, V3)
    check("加视频 200 added=true count=1",
          status == 200 and payload.get("added") is True and as_int(payload.get("video_count")) == 1,
          "status=%s added=%s count=%s" % (status, payload.get("added"), payload.get("video_count")))
    status_d, detail = coll_detail(cid, "user01")
    check("合集详情条数 1 且 video_count 一致",
          status_d == 200 and as_int(detail.get("count")) == 1 and
          coll_video_count(cid, "user01") == 1,
          "count=%s video_count=%s" % (detail.get("count"), coll_video_count(cid, "user01")))


@scenario("合集", "S05", "普通用户", "重复加同一视频", "200 added=false，count 仍 1")
def coll_s05(ctx):
    cid = ctx.get("coll_s03")
    status, payload = add_video_to_coll("user01", cid, V3)
    check("重复加 200 added=false", status == 200 and payload.get("added") is False,
          "status=%s added=%s" % (status, payload.get("added")))
    check("重复加不增加计数", as_int(payload.get("video_count")) == 1 and
          coll_video_count(cid, "user01") == 1,
          "video_count=%s" % payload.get("video_count"))


@scenario("合集", "S06", "普通用户", "移出视频", "200 removed=true，count=0")
def coll_s06(ctx):
    cid = ctx.get("coll_s03")
    status, payload = call("user01", "/api/collections/%d/videos/%d" % (cid, V3), "DELETE")
    check("移出视频 200 removed=true count=0",
          status == 200 and payload.get("removed") is True and
          as_int(payload.get("video_count")) == 0,
          "status=%s removed=%s count=%s" % (status, payload.get("removed"), payload.get("video_count")))
    check("移出后详情 count=0（0 不被 falsy 误判）",
          coll_count_field(cid, "user01") == 0 and coll_video_count(cid, "user01") == 0,
          "count=%s video_count=%s" % (coll_count_field(cid, "user01"),
                                       coll_video_count(cid, "user01")))


@scenario("合集", "S07", "普通用户", "删除合集", "200 deleted=true，列表不含")
def coll_s07(ctx):
    cid = ctx.get("coll_s03")
    status, payload = call("user01", "/api/collections/%d" % cid, "DELETE")
    check("删除合集 200 deleted=true",
          status == 200 and payload.get("deleted") is True,
          "status=%s deleted=%s" % (status, payload.get("deleted")))
    status_d, payload_d = coll_detail(cid, "user01")
    check("删后详情 404 collection_not_found",
          status_d == 404 and payload_d.get("error") == "collection_not_found",
          "status=%s error=%s" % (status_d, payload_d.get("error")))
    status_l, payload_l = call("user01", "/api/collections?user_id=1")
    ids = {as_int(item.get("id")) for item in (payload_l.get("items") or [])}
    check("删后列表不含该合集", cid not in ids, "cid=%s" % cid)


@scenario("合集", "S08", "他人", "看他人的公开合集", "200，count 与 owner 一致")
def coll_s08(ctx):
    status, payload = create_collection("user01", unique("H53公开合集"))
    cid = as_int((payload.get("collection") or {}).get("id"))
    add_video_to_coll("user01", cid, V1)
    owner_count = coll_video_count(cid, "user01")
    status_o, payload_o = coll_detail(cid, "user02")
    check("他人读 user01 公开合集 200", status_o == 200, "status=%s" % status_o)
    check("他人看到的条数与 owner 一致（公开视频）",
          as_int(payload_o.get("count")) == 1 and
          coll_video_count(cid, "user02") == owner_count,
          "other=%s owner=%s" % (payload_o.get("count"), owner_count))
    check("他人 is_owner=false", payload_o.get("is_owner") is False,
          "is_owner=%s" % payload_o.get("is_owner"))


@scenario("合集", "S09", "普通用户", "标题 1 字", "201")
def coll_s09(ctx):
    status, payload = create_collection("user01", "合")
    check("1 字标题 201", status == 201, "status=%s error=%s"
          % (status, payload.get("error")))
    cid = as_int((payload.get("collection") or {}).get("id"))
    if cid:
        call("user01", "/api/collections/%d" % cid, "DELETE")


@scenario("合集", "S10", "普通用户", "标题 30 字", "201")
def coll_s10(ctx):
    status, payload = create_collection("user01", "合" * 30)
    check("30 字标题 201", status == 201, "status=%s error=%s"
          % (status, payload.get("error")))
    cid = as_int((payload.get("collection") or {}).get("id"))
    if cid:
        call("user01", "/api/collections/%d" % cid, "DELETE")


@scenario("合集", "S11", "普通用户", "标题 31 字", "400 invalid_title")
def coll_s11(ctx):
    status, payload = create_collection("user01", "合" * 31)
    check("31 字标题 400 invalid_title",
          status == 400 and payload.get("error") == "invalid_title",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("合集", "S12", "普通用户", "空标题 / 纯空格", "400 invalid_title")
def coll_s12(ctx):
    for label, title in (("空字符串", ""), ("纯空格", "   ")):
        status, payload = create_collection("user01", title)
        check("%s 标题 400 invalid_title" % label,
              status == 400 and payload.get("error") == "invalid_title",
              "status=%s error=%s" % (status, payload.get("error")))


@scenario("合集", "S13", "普通用户", "超长标题 200 字", "400 invalid_title")
def coll_s13(ctx):
    status, payload = create_collection("user01", "合" * 200)
    check("200 字标题 400 invalid_title",
          status == 400 and payload.get("error") == "invalid_title",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("合集", "S14", "普通用户", "空合集详情", "200，count=0（非 falsy）")
def coll_s14(ctx):
    status, payload = create_collection("user01", unique("H53空合集"))
    cid = as_int((payload.get("collection") or {}).get("id"))
    check("空合集创建 201", status == 201 and cid > 0, "status=%s cid=%s" % (status, cid))
    status_d, detail = coll_detail(cid, "user01")
    check("空合集 count 精确为 0（不是缺失）",
          status_d == 200 and as_int(detail.get("count")) == 0 and
          as_int((detail.get("collection") or {}).get("video_count")) == 0 and
          (detail.get("videos") or []) == [],
          "count=%s video_count=%s" % (detail.get("count"),
                                       (detail.get("collection") or {}).get("video_count")))


@scenario("合集", "S15", "普通用户", "加不存在的视频", "404 video_not_found")
def coll_s15(ctx):
    status, payload = create_collection("user01", unique("H53坏视频合集"))
    cid = as_int((payload.get("collection") or {}).get("id"))
    status2, payload2 = add_video_to_coll("user01", cid, 999999999)
    check("加不存在视频 404 video_not_found",
          status2 == 404 and payload2.get("error") == "video_not_found",
          "status=%s error=%s" % (status2, payload2.get("error")))
    check("失败后计数仍 0", coll_video_count(cid, "user01") == 0,
          "video_count=%s" % coll_video_count(cid, "user01"))


@scenario("合集", "S16", "他人", "往我合集加私密视频", "404 video_not_found")
def coll_s16(ctx):
    status, payload = create_collection("user02", unique("H53他人私密合集"))
    cid = as_int((payload.get("collection") or {}).get("id"))
    status_a, payload_a = add_video_to_coll("user02", cid, V_PRIV)
    # H56 P2-1：合集添加按 owner 视角校验可见性，他人私密视频 404。
    check("他人把私密视频加入自己合集 404",
          status_a == 404 and payload_a.get("error") == "video_not_found",
          "status=%s error=%s" % (status_a, payload_a.get("error")))
    status_d, detail = coll_detail(cid, "user02")
    check("私密视频不出现在他人合集（count=0）",
          status_d == 200 and as_int(detail.get("count")) == 0 and
          as_int((detail.get("collection") or {}).get("video_count")) == 0,
          "count=%s video_count=%s" % (detail.get("count"),
                                       (detail.get("collection") or {}).get("video_count")))


@scenario("合集", "S17", "他人", "删我的合集", "403 forbidden")
def coll_s17(ctx):
    status, payload = create_collection("user01", unique("H53被越权删"))
    cid = as_int((payload.get("collection") or {}).get("id"))
    status2, payload2 = call("user02", "/api/collections/%d" % cid, "DELETE")
    check("他人删我合集 403 forbidden",
          status2 == 403 and payload2.get("error") == "forbidden",
          "status=%s error=%s" % (status2, payload2.get("error")))
    check("越权删除失败后合集仍存在", coll_detail(cid, "user01")[0] == 200, "cid=%s" % cid)


@scenario("合集", "S18", "他人", "往我的合集加视频", "403 forbidden")
def coll_s18(ctx):
    status, payload = create_collection("user01", unique("H53被越权加"))
    cid = as_int((payload.get("collection") or {}).get("id"))
    status2, payload2 = add_video_to_coll("user02", cid, V3)
    check("他人往我合集加视频 403 forbidden",
          status2 == 403 and payload2.get("error") == "forbidden",
          "status=%s error=%s" % (status2, payload2.get("error")))
    check("越权加视频后计数仍 0", coll_video_count(cid, "user01") == 0,
          "video_count=%s" % coll_video_count(cid, "user01"))


@scenario("合集", "S19", "普通用户", "删不存在 / 重复删除合集", "404 collection_not_found")
def coll_s19(ctx):
    status, payload = call("user01", "/api/collections/999999999", "DELETE")
    check("删不存在合集 404 collection_not_found",
          status == 404 and payload.get("error") == "collection_not_found",
          "status=%s error=%s" % (status, payload.get("error")))
    status_c, payload_c = create_collection("user01", unique("H53重复删"))
    cid = as_int((payload_c.get("collection") or {}).get("id"))
    call("user01", "/api/collections/%d" % cid, "DELETE")
    status2, payload2 = call("user01", "/api/collections/%d" % cid, "DELETE")
    check("重复删除 404",
          status2 == 404 and payload2.get("error") == "collection_not_found",
          "status=%s error=%s" % (status2, payload2.get("error")))


@scenario("合集", "S20", "普通用户", "video_count 与详情一致", "0/1 精确，删后回落")
def coll_s20(ctx):
    status, payload = create_collection("user01", unique("H53计数一致性"))
    cid = as_int((payload.get("collection") or {}).get("id"))
    add_video_to_coll("user01", cid, V1)
    status_d, detail = coll_detail(cid, "user01")
    check("加 1 条后 video_count/count/len 三处一致",
          status_d == 200 and as_int(detail.get("count")) == 1 and
          as_int((detail.get("collection") or {}).get("video_count")) == 1 and
          len(detail.get("videos") or []) == 1,
          "count=%s video_count=%s len=%d"
          % (detail.get("count"), (detail.get("collection") or {}).get("video_count"),
             len(detail.get("videos") or [])))
    status_del, _ = call("user01", "/api/videos/%d" % V1, "DELETE")
    check("删除合集内视频 200", status_del == 200, "status=%s" % status_del)
    # owner 视角：CollectionVideoVisible 的 author_id 分支看全部（含已删）；
    # 他人视角：deleted 被过滤。两个视角都要精确断言，0 不能靠 falsy。
    owner_after_del = coll_video_count(cid, "user01")
    other_after_del = coll_video_count(cid, "user02")
    check("删后他人视角计数精确为 0", other_after_del == 0 and coll_count_field(cid, "user02") == 0,
          "other_video_count=%s other_count=%s" % (other_after_del,
                                                   coll_count_field(cid, "user02")))
    if owner_after_del != 0:
        observe("owner 合集仍计入自己已删视频（P2 展示口径）：owner=%s other=%s"
                % (owner_after_del, other_after_del), "collection_id=%s" % cid)
    status_r, _ = call("user01", "/api/videos/%d/restore" % V1, "POST", {})
    check("恢复视频 200 且 owner/他人计数回到 1",
          status_r == 200 and coll_video_count(cid, "user01") == 1 and
          coll_video_count(cid, "user02") == 1,
          "status=%s owner=%s other=%s" % (status_r, coll_video_count(cid, "user01"),
                                           coll_video_count(cid, "user02")))
    # 私密视频对他人过滤后必须是 0（不能用 falsy 判断）
    status_p, payload_p = create_collection("user01", unique("H53私密过滤"))
    cid2 = as_int((payload_p.get("collection") or {}).get("id"))
    add_video_to_coll("user01", cid2, V_PRIV)
    check("owner 看私密视频条数 1", coll_video_count(cid2, "user01") == 1,
          "video_count=%s" % coll_video_count(cid2, "user01"))
    check("他人看同一合集条数精确为 0", coll_video_count(cid2, "user02") == 0 and
          coll_count_field(cid2, "user02") == 0,
          "video_count=%s count=%s" % (coll_video_count(cid2, "user02"),
                                       coll_count_field(cid2, "user02")))


# ================================================================ C 弹幕 + @

@scenario("弹幕", "S01", "游客", "匿名读弹幕", "200")
def danmaku_s01(ctx):
    status, payload = call(None, "/api/videos/%d/danmaku" % V3)
    check("匿名 GET 弹幕 200", status == 200, "status=%s" % status)
    check("count 与 items 一致",
          as_int(payload.get("count")) == len(payload.get("items") or []),
          "count=%s items=%d" % (payload.get("count"), len(payload.get("items") or [])))


@scenario("弹幕", "S02", "游客", "匿名发弹幕", "401")
def danmaku_s02(ctx):
    status, payload = post_danmaku(None, V3, unique("H53游客弹幕"))
    check("匿名发弹幕 401", status == 401, "status=%s" % status)


@scenario("弹幕", "S03", "普通用户", "发合法弹幕", "201，字段回显")
def danmaku_s03(ctx):
    content = unique("H53弹幕")
    status, payload = post_danmaku("user01", V3, content, 1000, "#ff0000")
    item = payload.get("item") or {}
    check("合法弹幕 201 且字段正确",
          status == 201 and item.get("content") == content and
          as_int(item.get("time_ms")) == 1000 and item.get("color") == "#ff0000",
          "status=%s time_ms=%s color=%s" % (status, item.get("time_ms"), item.get("color")))
    ctx["danmaku_s03"] = as_int(item.get("id"))


@scenario("弹幕", "S04", "普通用户", "@中文昵称", "201，mention 带 danmaku_id")
def danmaku_s04(ctx):
    before = notif_ids("user03")
    content = "@橘猫日记 " + unique("H53弹幕提及")
    status, payload = post_danmaku("user01", V3, content, 1200)
    did = as_int((payload.get("item") or {}).get("id"))
    check("@昵称弹幕 201", status == 201 and did > 0, "status=%s id=%s" % (status, did))
    hits = new_notifs("user03", before, "H53弹幕提及", "mention", danmaku_id=did)
    check("被提及者收到 1 条带 danmaku_id 的 mention", len(hits) == 1,
          "count=%d did=%s" % (len(hits), did))
    item = hits[0] if hits else {}
    check("mention 的 video_id/actor_id 正确",
          as_int(item.get("video_id")) == V3 and as_int(item.get("actor_id")) == 1,
          "video_id=%s actor_id=%s" % (item.get("video_id"), item.get("actor_id")))


@scenario("弹幕", "S05", "普通用户", "@ 不存在的昵称", "201，无通知")
def danmaku_s05(ctx):
    before = notif_ids("user03")
    status, payload = post_danmaku("user01", V3, "@zzz查无此人H53 " + unique("H53弹幕无效"), 1300)
    did = as_int((payload.get("item") or {}).get("id"))
    check("@无效昵称弹幕 201", status == 201 and did > 0, "status=%s" % status)
    check("无效昵称不产生 mention",
          not new_notifs("user03", before, "", "mention", danmaku_id=did),
          "did=%s" % did)


@scenario("弹幕", "S06", "普通用户", "@ 自己", "201，无通知")
def danmaku_s06(ctx):
    before = notif_ids("user01")
    status, payload = post_danmaku("user01", V3, "@山野小食光 " + unique("H53弹幕自@"), 1400)
    did = as_int((payload.get("item") or {}).get("id"))
    check("@自己弹幕 201", status == 201, "status=%s" % status)
    check("自己 @ 自己不产生 mention",
          not new_notifs("user01", before, "", "mention", danmaku_id=did),
          "did=%s" % did)


@scenario("弹幕", "S07", "普通用户", "空内容", "400 invalid_content")
def danmaku_s07(ctx):
    status, payload = post_danmaku("user01", V3, "", 1000)
    check("空弹幕 400 invalid_content",
          status == 400 and payload.get("error") == "invalid_content",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("弹幕", "S08", "普通用户", "纯空格", "400 invalid_content")
def danmaku_s08(ctx):
    status, payload = post_danmaku("user01", V3, "   ", 1000)
    check("纯空格弹幕 400 invalid_content",
          status == 400 and payload.get("error") == "invalid_content",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("弹幕", "S09", "普通用户", "50 字弹幕", "201")
def danmaku_s09(ctx):
    status, payload = post_danmaku("user01", V3, "弹" * 50, 1500)
    check("50 字弹幕 201", status == 201, "status=%s error=%s"
          % (status, payload.get("error")))


@scenario("弹幕", "S10", "普通用户", "51 字弹幕", "400 invalid_content")
def danmaku_s10(ctx):
    status, payload = post_danmaku("user01", V3, "弹" * 51, 1600)
    check("51 字弹幕 400", status == 400 and payload.get("error") == "invalid_content",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("弹幕", "S11", "普通用户", "超长 200 字弹幕", "400 invalid_content")
def danmaku_s11(ctx):
    status, payload = post_danmaku("user01", V3, "弹" * 200, 1700)
    check("200 字弹幕 400", status == 400 and payload.get("error") == "invalid_content",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("弹幕", "S12", "普通用户", "纯 emoji", "201，内容原样")
def danmaku_s12(ctx):
    content = "🎉" * 20
    status, payload = post_danmaku("user01", V3, content, 1800)
    got = (payload.get("item") or {}).get("content")
    check("20 个 emoji 弹幕 201 且原样", status == 201 and got == content,
          "status=%s len=%d" % (status, len(got or "")))


@scenario("弹幕", "S13", "普通用户", "time_ms=0", "201")
def danmaku_s13(ctx):
    status, payload = post_danmaku("user01", V3, unique("H53零时刻"), 0)
    check("time_ms=0 合法 201", status == 201 and
          as_int((payload.get("item") or {}).get("time_ms")) == 0,
          "status=%s time_ms=%s" % (status, (payload.get("item") or {}).get("time_ms")))


@scenario("弹幕", "S14", "普通用户", "time_ms 超视频时长", "400 invalid_time")
def danmaku_s14(ctx):
    status, payload = post_danmaku("user01", V3, unique("H53超时长"), 15001)
    check("超时长 400 invalid_time",
          status == 400 and payload.get("error") == "invalid_time",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("弹幕", "S15", "普通用户", "time_ms 负数", "400 invalid_time")
def danmaku_s15(ctx):
    status, payload = post_danmaku("user01", V3, unique("H53负时间"), -1)
    check("负 time_ms 400 invalid_time",
          status == 400 and payload.get("error") == "invalid_time",
          "status=%s error=%s" % (status, payload.get("error")))


@scenario("弹幕", "S16", "他人", "私密视频读/发弹幕", "404 video_not_found")
def danmaku_s16(ctx):
    status_r, payload_r = call("user02", "/api/videos/%d/danmaku" % V_PRIV)
    check("他人读私密视频弹幕 404",
          status_r == 404 and payload_r.get("error") == "video_not_found",
          "status=%s error=%s" % (status_r, payload_r.get("error")))
    status_w, payload_w = post_danmaku("user02", V_PRIV, unique("H53私密弹幕"), 100)
    check("他人发私密视频弹幕 404",
          status_w == 404 and payload_w.get("error") == "video_not_found",
          "status=%s error=%s" % (status_w, payload_w.get("error")))
    status_g, _ = call(None, "/api/videos/%d/danmaku" % V_PRIV)
    check("游客读私密视频弹幕 404", status_g == 404, "status=%s" % status_g)


@scenario("弹幕", "S17", "他人", "已删除视频发弹幕", "404 video_not_found")
def danmaku_s17(ctx):
    status, payload = post_danmaku("user02", V_DEL, unique("H53已删弹幕"), 100)
    check("他人发已删视频弹幕 404",
          status == 404 and payload.get("error") == "video_not_found",
          "status=%s error=%s" % (status, payload.get("error")))
    status_a, payload_a = post_danmaku("user01", V_DEL, unique("H53作者已删弹幕"), 100)
    if status_a == 201:
        observe("作者可对已删除视频发弹幕（P1）：status=201 id=%s"
                % as_int((payload_a.get("item") or {}).get("id")), "video_id=%s" % V_DEL)


@scenario("弹幕", "S18", "被封禁用户", "封禁用户发弹幕", "403 account_banned")
def danmaku_s18(ctx):
    status, payload = post_danmaku("user09", V3, unique("H53封禁弹幕"), 1000)
    check("封禁用户发弹幕 403 account_banned",
          status == 403 and payload.get("error") == "account_banned",
          "status=%s error=%s" % (status, payload.get("error")))
    status_l, _ = call("user09", "/api/videos/%d/danmaku" % V3)
    check("封禁用户读弹幕也 403（闸门全拦）", status_l == 403, "status=%s" % status_l)


@scenario("弹幕", "S19", "普通用户", "连点 5 次 + 20 条爆发", "全 201，无去重")
def danmaku_s19(ctx):
    before = as_int(db_scalar("SELECT COALESCE(MAX(id),0) FROM danmaku"))
    statuses = []
    content = unique("H53连点弹幕")
    for _ in range(5):
        statuses.append(post_danmaku("user01", V3, content, 2000)[0])
    check("同一内容连点 5 次均 201（弹幕不去重）",
          statuses == [201] * 5, "statuses=%s" % statuses)
    burst = []
    for i in range(20):
        status, payload = post_danmaku("user01", V3, "H53爆发-%02d" % i, 3000 + i)
        burst.append(status)
    check("20 条爆发全部 201", burst == [201] * 20,
          "ok=%d/%d" % (burst.count(201), len(burst)))
    status, payload = call(None, "/api/videos/%d/danmaku?after_id=%d&limit=200" % (V3, before))
    items = payload.get("items") or []
    ids = [as_int(item.get("id")) for item in items]
    check("增量拉取 25 条不重不漏",
          status == 200 and len(items) == 25 and len(set(ids)) == 25 and
          ids == sorted(ids) and min(ids) > before,
          "count=%d unique=%d min=%s before=%s" % (len(items), len(set(ids)),
                                                   min(ids) if ids else None, before))
    ctx["danmaku_before_burst"] = before


@scenario("弹幕", "S20", "普通用户", "增量 after_id + 计数一致", "不重不漏，count=DB")
def danmaku_s20(ctx):
    before_max = as_int(db_scalar("SELECT COALESCE(MAX(id),0) FROM danmaku"))
    _, payload = call(None, "/api/videos/%d/danmaku?limit=200" % V3)
    api_count = as_int(payload.get("count"))
    db_count = as_int(db_scalar("SELECT COUNT(*) FROM danmaku WHERE video_id=?", (V3,)))
    check("弹幕 API count 与 DB 行数一致", api_count == db_count,
          "api=%s db=%s" % (api_count, db_count))
    status, payload = post_danmaku("user01", V3, unique("H53增量末条"), 3500)
    new_id = as_int((payload.get("item") or {}).get("id"))
    status_inc, payload_inc = call(None, "/api/videos/%d/danmaku?after_id=%d" % (V3, before_max))
    items = payload_inc.get("items") or []
    check("after_id 增量只返回新增 1 条",
          status_inc == 200 and len(items) == 1 and as_int(items[0].get("id")) == new_id,
          "count=%d new_id=%s" % (len(items), new_id))
    check("增量无重复（首条 id > after_id）",
          all(as_int(item.get("id")) > before_max for item in items),
          "before_max=%s" % before_max)
    # @ 提及通知数：S04 的 1 条 + 连点/爆发内容不含 @，总数应为 1
    hits = [n for n in notifications("user03")[1]
            if n.get("type") == "mention" and as_int(n.get("video_id")) == V3
            and "H53弹幕提及" in (n.get("content") or "")]
    check("弹幕 mention 通知数精确为 1", len(hits) == 1, "count=%d" % len(hits))


# ---------------------------------------------------------------- 运行器

def run(only=None):
    ensure_isolated()
    reset_fixtures()
    ensure_tokens()
    ban_user09()
    ctx = {"base": BASE, "db": DB_PATH}
    total_ok = 0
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
                total_ok += 1
            if not only:
                print("[场景完成] %s %s %s -> %s" % (point, sid, title,
                                                     "PASS" if scene_ok else "FAIL"))
    finally:
        unban_user09()
    failures = sum(1 for _, _, ok, _ in CHECKS if not ok)
    print("")
    for point in ("评论", "合集", "弹幕"):
        stat = point_stats.get(point)
        if stat:
            print("[矩阵] %s 场景 %d/%d 通过" % (point, stat["ok"], stat["total"]))
    print("observes=%d" % len(OBSERVES))
    print("checks=%d failures=%d" % (len(CHECKS), failures))
    return 0 if failures == 0 else 1


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--only", default="",
                        help="只跑指定场景，如 合集:S17 或 S17（逗号分隔）")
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
