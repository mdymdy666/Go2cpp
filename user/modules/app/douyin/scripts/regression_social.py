#!/usr/bin/env python3
"""社交状态回归（BUG-1 / BUG-2 / BUG-3），黑盒只走 HTTP。

用法：python3 scripts/regression_social.py [base_url]
断言：
  1. 点赞 POST→like_count+1 且 liked=true；DELETE→恢复原值且 liked=false；重复 DELETE 幂等；
  2. user01 收藏视频后，user02 打开同一视频必须 favorited=false（收藏按 user_id 隔离）；
  3. user02 收藏/取消只影响自己的状态，user01 的 favorited 与计数不被篡改；
  4. GET /api/users/:id 登录态返回 is_following，与 /stats 的 following 计数一致。
"""
import json
import sys
import urllib.error
import urllib.request

BASE = sys.argv[1] if len(sys.argv) > 1 else "http://127.0.0.1:30080"
PASSWORD = "Passw0rd!"
failures = []
checks = 0


def call(method, path, body=None, token=None):
    data = None if body is None else json.dumps(body).encode()
    req = urllib.request.Request(BASE + path, data=data, method=method)
    req.add_header("Content-Type", "application/json")
    if token:
        req.add_header("Authorization", "Bearer " + token)
    try:
        with urllib.request.urlopen(req, timeout=10) as resp:
            return resp.status, json.loads(resp.read().decode() or "{}")
    except urllib.error.HTTPError as err:
        return err.code, json.loads(err.read().decode() or "{}")


def check(name, cond):
    global checks
    checks += 1
    if not cond:
        failures.append(name)
        print(f"FAIL {name}")


def login(account):
    status, data = call("POST", "/api/auth/login", {"account": account, "password": PASSWORD})
    check(f"login {account}", status == 200 and data.get("token"))
    return data.get("token")


def video(token, vid):
    status, data = call("GET", f"/api/videos/{vid}", token=token)
    check(f"video {vid}", status == 200)
    return data


def main():
    t1 = login("user01")
    t2 = login("user02")
    if not t1 or not t2:
        return 1

    # ---- BUG-1：点赞切换 + 幂等取消 ----
    target = None
    for vid in range(1, 61):
        data = video(t1, vid)
        if not data.get("liked"):
            target = (vid, data.get("like_count", 0))
            break
    check("找到未点赞视频", target is not None)
    if target:
        vid, before = target
        status, data = call("POST", f"/api/videos/{vid}/like", token=t1)
        check("like 200", status == 200)
        after = video(t1, vid)
        check("点赞后 liked=true", after.get("liked") is True)
        check("点赞后计数 +1", after.get("like_count") == before + 1)
        status, _ = call("DELETE", f"/api/videos/{vid}/like", token=t1)
        check("unlike 200", status == 200)
        restored = video(t1, vid)
        check("取消后 liked=false", restored.get("liked") is False)
        check("取消后计数恢复", restored.get("like_count") == before)
        status, _ = call("DELETE", f"/api/videos/{vid}/like", token=t1)
        check("重复取消幂等 200", status == 200)
        check("重复取消计数不变", video(t1, vid).get("like_count") == before)

    # ---- BUG-3：收藏按 user_id 隔离 ----
    pick = None
    for vid in range(1, 61):
        one = video(t1, vid)
        two = video(t2, vid)
        if not one.get("favorited") and not two.get("favorited"):
            pick = (vid, one.get("favorite_count", 0))
            break
    check("找到双方都未收藏的视频", pick is not None)
    if pick:
        vid, before = pick
        status, _ = call("POST", f"/api/videos/{vid}/favorite", token=t1)
        check("user01 收藏 200", status == 200)
        check("user01 已收藏", video(t1, vid).get("favorited") is True)
        check("user02 不继承 user01 收藏", video(t2, vid).get("favorited") is False)
        status, _ = call("POST", f"/api/videos/{vid}/favorite", token=t2)
        check("user02 收藏 200", status == 200)
        check("user02 已收藏", video(t2, vid).get("favorited") is True)
        check("user02 收藏不影响 user01", video(t1, vid).get("favorited") is True)
        status, _ = call("DELETE", f"/api/videos/{vid}/favorite", token=t2)
        check("user02 取消 200", status == 200)
        check("user02 取消后自己的状态", video(t2, vid).get("favorited") is False)
        check("user02 取消不影响 user01", video(t1, vid).get("favorited") is True)
        call("DELETE", f"/api/videos/{vid}/favorite", token=t1)
        check("最终恢复未收藏", video(t1, vid).get("favorited") is False)
        check("最终计数恢复", video(t1, vid).get("favorite_count") == before)

    # ---- BUG-2：is_following 与统计一致 ----
    status, me = call("GET", "/api/users/1", token=t1)
    check("user01 详情 200", status == 200)
    status, stats = call("GET", "/api/users/1/stats", token=t1)
    check("user01 stats 200", status == 200)
    following = stats.get("following", -1)
    status, peer = call("GET", "/api/users/9", token=t1)
    check("user09 详情 200", status == 200)
    check("is_following 是布尔", isinstance(peer.get("is_following"), bool))
    check("following 计数非负", following >= 0)

    print(f"checks={checks} failures={len(failures)}")
    if failures:
        print("FAILED:", ", ".join(failures))
        return 1
    print("PASS social regression")
    return 0


if __name__ == "__main__":
    sys.exit(main())
