# -*- coding: utf-8 -*-
"""L2 在线人数验证：纯 HTTP（urllib），可选 sqlite3 时间旅行验证 60s 窗口。

前置：douyin --serve 运行在 127.0.0.1:30080；账号 user01/user02/user03 密码 Passw0rd!。
用法：python3 scripts/verify_live_viewers.py
      DOUYIN_DB=/tmp/douyin-l2/douyin.db python3 scripts/verify_live_viewers.py
说明：A8/A15 需要能写测试 DB 副本（默认 /tmp/douyin-l2/douyin.db）；DB 不可用时跳过。
输出：checks=N failures=0，退出码 0（全过）/ 1（有失败）。
"""
import json
import os
import sqlite3
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

BASE = os.environ.get("DOUYIN_BASE", "http://127.0.0.1:30080")
DB = os.environ.get("DOUYIN_DB", "/tmp/douyin-l2/douyin.db")

checks = []


def check(name, ok, detail=""):
    checks.append((name, bool(ok), detail))
    print(("PASS " if ok else "FAIL ") + name + ((" | " + detail) if detail else ""))


def req(method, path, body=None, token=None):
    headers = {"Accept": "application/json"}
    data = None
    if body is not None:
        data = json.dumps(body).encode()
        headers["Content-Type"] = "application/json"
    if token:
        headers["Authorization"] = "Bearer " + token
    request = urllib.request.Request(BASE + path, data=data, headers=headers,
                                     method=method)
    try:
        with urllib.request.urlopen(request, timeout=10) as response:
            payload = response.read()
            return response.status, json.loads(payload or b"{}")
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
    if status != 200 or "token" not in data:
        raise RuntimeError(f"登录失败 {account}: {status} {data}")
    return data["token"], int(data["user"]["id"])


def age_last_seen(session_id, user_id, seconds):
    """把某观众 last_seen 改成 now-seconds（测试夹具；仅测试 DB 副本）。"""
    conn = sqlite3.connect(DB, timeout=5)
    try:
        now = int(time.time())
        cur = conn.execute(
            "UPDATE live_viewers SET last_seen = ? WHERE session_id = ? AND user_id = ?",
            (now - seconds, session_id, user_id))
        conn.commit()
        return cur.rowcount
    finally:
        conn.close()


def count_viewer_rows(session_id):
    conn = sqlite3.connect(DB, timeout=5)
    try:
        return conn.execute(
            "SELECT COUNT(*) FROM live_viewers WHERE session_id = ?",
            (session_id,)).fetchone()[0]
    finally:
        conn.close()


def main():
    try:
        token1, _ = login("user01")
        token2, user2 = login("user02")
        token3, _ = login("user03")
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL 登录: {exc}")
        return 1

    status, data = req("POST", "/api/live/rooms", {"title": "L2 在线人数验证"}, token1)
    session = data.get("session") or {}
    check("A1 user01 开播 201", status == 201 and bool(session.get("id")),
          f"{status} {data}")
    session_id = int(session.get("id") or 0)
    if session_id <= 0:
        print("FAIL 无法继续：开播未返回 session")
        return 1

    status, data = req("POST", f"/api/live/{session_id}/join", {}, token2)
    check("A2 user02 join 200", status == 200 and data.get("ok") is True,
          f"{status} {data}")

    status, info = req("GET", f"/api/live/{session_id}")
    check("A3 join 后 viewer_count>=1",
          status == 200 and info.get("viewer_count", 0) >= 1,
          f"count={info.get('viewer_count')}")

    status, data = req("POST", f"/api/live/{session_id}/join", {}, token3)
    status, info = req("GET", f"/api/live/{session_id}")
    check("A4 第三个用户 join 后 viewer_count>=2",
          status == 200 and info.get("viewer_count", 0) >= 2,
          f"count={info.get('viewer_count')}")

    status, _ = req("POST", f"/api/live/{session_id}/join")
    check("A5 未登录 join 401", status == 401, f"status={status}")

    status, data = req("POST", f"/api/live/{session_id}/join", {}, token2)
    status, info = req("GET", f"/api/live/{session_id}")
    # H11 起在线人数 = 60s 活跃观众 + 主播本人（LiveOnlineCount，四出口一致）：
    # 本场景 user02/user03 两个观众 + 主播 user01 = 3；重复 join 仍是 3。
    check("A6 重复 join 不重复计数（=3，含主播）",
          data.get("viewer_count") == 3 and info.get("viewer_count") == 3,
          f"join={data.get('viewer_count')} detail={info.get('viewer_count')}")

    status, rooms = req("GET", "/api/live/rooms")
    room = next((r for r in rooms.get("items", []) if r.get("id") == session_id), None)
    check("A7 房间列表 viewer_count>=2",
          status == 200 and room is not None and room.get("viewer_count", 0) >= 2,
          f"count={room.get('viewer_count') if room else None}")

    db_available = Path(DB).exists()
    if db_available:
        try:
            aged = age_last_seen(session_id, user2, 120)
            status, info = req("GET", f"/api/live/{session_id}")
            # user02 过期后只剩 user03 一个活跃观众 + 主播 = 2（H11 主播 +1 口径）。
            check("A8 超过 60s 的观众不计数（=2，含主播）",
                  aged == 1 and status == 200 and info.get("viewer_count") == 2,
                  f"aged={aged} count={info.get('viewer_count')}")
        except Exception as exc:  # noqa: BLE001
            check("A8 超过 60s 的观众不计数（=2，含主播）", False, f"DB 夹具失败: {exc}")
    else:
        print(f"SKIP A8 60s 窗口：DB 不可用（{DB}）")

    status, data = req("POST", f"/api/live/{session_id}/end", {}, token1)
    check("A9 主播结束直播 200",
          status == 200 and (data.get("session") or {}).get("status") == "ended",
          f"{status}")

    status, info = req("GET", f"/api/live/{session_id}")
    ended_ok = status == 404 or (status == 200 and info.get("status") == "ended")
    check("A10 结束后详情 404/ended", ended_ok, f"status={status}")
    check("A11 结束后 viewer_count=0",
          status == 404 or info.get("viewer_count") == 0,
          f"count={info.get('viewer_count')}")

    status, rooms = req("GET", "/api/live/rooms")
    check("A12 结束后房间列表不含该房间",
          status == 200 and all(r.get("id") != session_id
                                for r in rooms.get("items", [])))

    status, _ = req("POST", f"/api/live/{session_id}/join", {}, token2)
    check("A13 已结束房间 join 409", status == 409, f"status={status}")

    status, _ = req("POST", "/api/live/99999999/join", {}, token2)
    check("A14 不存在的房间 join 404", status == 404, f"status={status}")

    if db_available:
        try:
            rows = count_viewer_rows(session_id)
            check("A15 结束后 live_viewers 已清理", rows == 0, f"rows={rows}")
        except Exception as exc:  # noqa: BLE001
            check("A15 结束后 live_viewers 已清理", False, f"DB 查询失败: {exc}")
    else:
        print(f"SKIP A15 清理直查：DB 不可用（{DB}）")

    failed = [name for name, ok, _ in checks if not ok]
    print(f"checks={len(checks)} failures={len(failed)}")
    return 0 if not failed else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001
        print(f"FAIL 未捕获异常: {exc}")
        sys.exit(1)
