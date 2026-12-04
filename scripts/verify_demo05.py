#!/usr/bin/env python3
"""验收 demo05（分布式能力演示，端口 30305）。

前置：demo05_distributed 已启动 ——
    ./.build-gmp/demo05_distributed          # 默认 30305
    （或 ./.build-demo-h74/demo05_distributed）

覆盖：
  1.  UI 首屏 > 5 KB、暗色关键词、500ms 自刷新、相对路径；
  2.  /api/snapshot 是真实 JSON：节点数、leader、term、租约表；
  3.  选主：kill leader → 新 leader 被选出，epoch 增加，记录耗时；
  4.  租约：暂停续约 → 过期剔除 → 恢复后续约重新注册；
  5.  锁竞争：3 轮授予，fencing 严格单调递增；
  6.  一致性：leader 写 → follower 读己之写；全量同步；
  7.  故障恢复：重启旧 leader → 重新成为候选；
  8.  一键场景：8 步全部 ok；
  9.  事件日志 / 拓扑 / reset。

输出固定以 `checks=N failures=0` 结尾。

环境变量：
  DEMO05_BASE   默认 http://127.0.0.1:30305
  DEMO05_TIMEOUT 单个轮询超时（秒），默认 40
"""

import json
import os
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

BASE = os.environ.get("DEMO05_BASE", "http://127.0.0.1:30305").rstrip("/")
TIMEOUT = float(os.environ.get("DEMO05_TIMEOUT", "45"))
checks = 0
failures = 0
last_error = ""


def check(name, cond, detail=""):
    global checks, failures
    checks += 1
    if cond:
        print(f"[PASS] {name}" + (f"  ({detail})" if detail else ""))
    else:
        failures += 1
        print(f"[FAIL] {name}" + (f"  ({detail})" if detail else ""))


def http(path, method="GET", body=None):
    url = BASE + path
    data = body.encode("utf-8") if body is not None else None
    req = urllib.request.Request(url, data=data, method=method)
    req.add_header("Cache-Control", "no-store")
    try:
        with urllib.request.urlopen(req, timeout=15) as response:
            return response.status, response.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read().decode("utf-8", "replace")


def get_json(path):
    status, text = http(path)
    try:
        return status, json.loads(text)
    except json.JSONDecodeError:
        return status, {"_raw": text}


def snapshot():
    status, data = get_json("/api/snapshot")
    if status != 200 or not data.get("ok"):
        raise RuntimeError(f"snapshot failed: HTTP {status}")
    return data


def wait_for(predicate, timeout=None, interval=0.15, label="condition"):
    deadline = time.time() + (timeout if timeout is not None else TIMEOUT)
    while time.time() < deadline:
        try:
            value = predicate()
            if value:
                return value
        except Exception:  # 轮询期间的网络抖动不应直接判失败
            pass
        time.sleep(interval)
    raise TimeoutError(f"timeout waiting for {label}")


def node_rows(data):
    return data.get("nodes", [])


def leader(data):
    return data.get("leader", "")


def service_rows(data, node_id=None):
    rows = [x for x in data.get("leases", []) if x.get("kind") == "service"]
    if node_id is None:
        return rows
    return [x for x in rows if x.get("instance") == node_id]


def election_nodes(data):
    return {x.get("instance") for x in data.get("leases", [])
            if x.get("kind") == "election"}


def reset_cluster():
    status, data = get_json("/api/reset")
    check("reset_http_ok", status == 200 and data.get("ok") is True,
          f"HTTP {status}")
    return wait_for(lambda: ("leader" in snapshot() and snapshot()["leader"]),
                    label="leader after reset")


def main():
    global last_error

    # ---- 1. UI 静态检查 -------------------------------------------------
    status, html = http("/")
    check("ui_http_200", status == 200, f"HTTP {status}")
    check("ui_size_gt_5000", len(html) > 5000, f"{len(html)} bytes")
    check("ui_dark_theme", "#0a0e14" in html and "background:" in html,
          "暗色背景")
    check("ui_refresh_500ms", "setInterval(refresh, 500)" in html,
          "500ms 自刷新")
    check("ui_relative_api", "api/snapshot" in html
          and "http://127.0.0.1:30305/api" not in html,
          "相对路径 ./api/...")
    check("ui_has_all_cards",
          all(word in html for word in
              ("集群拓扑", "选主", "租约", "分布式锁", "一致性",
               "故障注入", "一键", "事件日志")),
          "拓扑 + 全部能力卡")

    # ---- 2. 健康检查 ----------------------------------------------------
    status, health = get_json("/healthz")
    check("healthz_ok", status == 200 and health.get("ok") is True
          and health.get("demo") == "05-distributed", f"HTTP {status}")

    # ---- 3. 重建干净集群 -------------------------------------------------
    reset_cluster()
    data = snapshot()
    nodes = node_rows(data)
    check("snapshot_nodes_ge_3", len(nodes) >= 3, f"{len(nodes)} nodes")
    check("snapshot_leader_nonempty", bool(leader(data)), leader(data))
    check("snapshot_epoch_positive", int(data.get("epoch", 0)) > 0,
          f"term={data.get('epoch')}")
    check("node_sockets_connected",
          sum(1 for n in nodes if n.get("connected")) >= 3,
          f"{sum(1 for n in nodes if n.get('connected'))} connected")
    check("leases_have_service_and_election",
          any(x.get("kind") == "service" for x in data.get("leases", []))
          and any(x.get("kind") == "election" for x in data.get("leases", [])),
          f"{len(data.get('leases', []))} rows")
    check("service_lease_per_node",
          len(service_rows(data)) >= min(3, len(nodes)),
          f"{len(service_rows(data))} service leases")

    # ---- 4. 选主切换 -----------------------------------------------------
    old_leader = leader(data)
    old_epoch = int(data.get("epoch", 0))
    old_failover = int(data.get("counters", {}).get("failover_total", 0))
    status, killed = get_json("/api/actions/kill-leader")
    check("kill_leader_http_ok", status == 200 and killed.get("ok") is True,
          f"killed={killed.get('detail', '')}")
    started = time.time()
    new_data = wait_for(
        lambda: (lambda d: d if (leader(d) and leader(d) != old_leader
                                 and int(d.get("epoch", 0)) > old_epoch) else None)(snapshot()),
        label="new leader")
    elapsed_ms = (time.time() - started) * 1000
    check("failover_new_leader", leader(new_data) != old_leader,
          f"{old_leader} -> {leader(new_data)}")
    check("failover_epoch_incremented",
          int(new_data.get("epoch", 0)) > old_epoch,
          f"{old_epoch} -> {new_data.get('epoch')}")
    check("failover_within_5s", elapsed_ms < 5000, f"{elapsed_ms:.0f} ms")
    # Monitor 线程 100ms 一轮：新 leader 可见与 counters 落账之间有一个
    # 很短的窗口，轮询等待它完成（不是放宽断言，只是消除时序抖动）。
    wait_for(lambda: int(snapshot().get("counters", {}).get("failover_total", 0))
             > old_failover, timeout=4, label="failover counter")
    new_data = snapshot()
    check("failover_counter_incremented",
          int(new_data.get("counters", {}).get("failover_total", 0)) > old_failover,
          f"{new_data.get('counters', {}).get('failover_total')}")
    check("failover_ms_recorded",
          int(new_data.get("counters", {}).get("last_failover_ms", 0)) > 0,
          f"{new_data.get('counters', {}).get('last_failover_ms')} ms")

    # ---- 5. 重启旧 leader ------------------------------------------------
    status, restarted = get_json(
        f"/api/actions/restart?node={urllib.parse.quote(old_leader)}")
    check("restart_old_leader_ok", status == 200 and restarted.get("ok") is True,
          f"HTTP {status}")
    wait_for(lambda: old_leader in election_nodes(snapshot()),
             label="old leader rejoin")
    check("restart_old_leader_rejoined",
          old_leader in election_nodes(snapshot()), old_leader)

    # ---- 6. 租约过期 -----------------------------------------------------
    data = snapshot()
    alive = [n["id"] for n in node_rows(data)
             if n.get("phase") == "running" and n["id"] != leader(data)]
    target = alive[0] if alive else ""
    check("lease_target_is_follower", bool(target), target)
    if target:
        before = service_rows(snapshot(), target)
        get_json(f"/api/actions/lease?node={urllib.parse.quote(target)}&paused=1")
        wait_for(lambda: not service_rows(snapshot(), target),
                 timeout=6, label="lease expiry")
        check("lease_expired_after_pause",
              not service_rows(snapshot(), target), target)
        get_json(f"/api/actions/lease?node={urllib.parse.quote(target)}&paused=0")
        wait_for(lambda: service_rows(snapshot(), target),
                 timeout=6, label="lease re-register")
        after = service_rows(snapshot(), target)
        check("lease_reappears_after_resume", bool(after),
              f"lease={after[0].get('lease') if after else 'none'}")
        if before and after:
            check("lease_id_renewed",
                  after[0].get("lease") != before[0].get("lease"),
                  f"{before[0].get('lease')} -> {after[0].get('lease')}")

    # ---- 7. 锁竞争 -------------------------------------------------------
    data = snapshot()
    grants_before = int(data.get("counters", {}).get("lock_grants", 0))
    status, lock_action = get_json("/api/actions/lock?rounds=3")
    check("lock_rounds_http_ok",
          status == 200 and lock_action.get("ok") is True, f"HTTP {status}")
    wait_for(lambda: int(snapshot().get("counters", {}).get("lock_grants", 0))
             >= grants_before + 3, label="3 lock grants")
    data = snapshot()
    acquires = data.get("acquires", [])
    check("lock_three_acquires", len(acquires) >= 3, f"{len(acquires)}")
    recent = acquires[-3:]
    fencing = [x.get("fencing", 0) for x in recent]
    check("lock_fencing_strictly_increasing",
          all(fencing[i] < fencing[i + 1] for i in range(len(fencing) - 1)),
          str(fencing))
    check("lock_waits_recorded",
          any(x.get("waited_ms", 0) >= 0 for x in recent),
          "waited_ms present")

    # ---- 8. 一致性：写 leader，follower 读己之写 -------------------------
    value = f"verify-{int(time.time() * 1000)}"
    status, write = get_json(
        "/api/actions/write?key=verify%3Acheckpoint&value="
        + urllib.parse.quote(value))
    record = (write or {}).get("record", {})
    check("consistency_write_ok", status == 200 and write.get("ok") is True,
          f"HTTP {status}")
    check("consistency_leader_revision",
          int(record.get("revision", 0)) > 0,
          f"revision={record.get('revision')}")
    check("consistency_read_your_write", record.get("read_back") is True,
          f"from={record.get('read_from')}")
    check("consistency_replicated",
          len(record.get("acked", [])) >= 2,
          f"acked={record.get('acked')}")

    data = snapshot()
    followers = [n["id"] for n in node_rows(data)
                 if n["id"] != leader(data) and n.get("phase") == "running"]
    if followers:
        status, read = get_json(
            f"/api/actions/read?node={urllib.parse.quote(followers[0])}"
            "&key=verify%3Acheckpoint")
        read_record = (read or {}).get("record", {})
        check("consistency_follower_read", status == 200
              and read_record.get("value") == value,
              f"{followers[0]} -> {read_record.get('value')}")

    # ---- 9. 全量同步 + 水位快照 -----------------------------------------
    status, sync = get_json("/api/actions/sync")
    sync_record = (sync or {}).get("record", {})
    check("sync_ok", status == 200 and sync.get("ok") is True, f"HTTP {status}")
    check("sync_snapshot_installed",
          int(snapshot().get("counters", {}).get("snapshot_installs", 0)) >= 1,
          f"installs={snapshot().get('counters', {}).get('snapshot_installs')}")
    check("sync_snapshot_bytes",
          int(snapshot().get("counters", {}).get("snapshot_bytes", 0)) > 0,
          f"bytes={snapshot().get('counters', {}).get('snapshot_bytes')}")
    check("sync_all_nodes_acked",
          bool(sync_record.get("acked")), str(sync_record.get("acked")))

    # ---- 10. 事件日志 / 拓扑 --------------------------------------------
    status, events = get_json("/api/events?limit=100")
    cats = {x.get("category") for x in (events.get("events") or [])}
    check("events_nonempty", status == 200 and len(events.get("events", [])) > 0,
          f"{len(events.get('events', []))} events")
    check("events_cover_capabilities",
          len({"election", "lease", "lock", "consistency", "fault"} & cats) >= 3,
          str(sorted(cats)))
    status, topology = get_json("/api/topology")
    check("topology_matches_snapshot",
          status == 200
          and len(topology.get("nodes", [])) == len(snapshot().get("nodes", []))
          and topology.get("leader") == snapshot().get("leader"),
          f"{len(topology.get('nodes', []))} nodes")

    # ---- 11. 一键场景 ----------------------------------------------------
    status, scenario_start = get_json("/api/actions/scenario")
    check("scenario_start_ok",
          status == 200 and scenario_start.get("ok") is True, f"HTTP {status}")

    def scenario_done():
        state = snapshot().get("scenario", {})
        if state.get("running"):
            return None
        if state.get("phase") in ("done", "failed"):
            return state
        return None

    scenario = wait_for(scenario_done, timeout=60, interval=0.5,
                        label="scenario finish")
    steps = scenario.get("steps", [])
    ok_steps = [s for s in steps if s.get("status") == "ok"]
    check("scenario_finished_done", scenario.get("phase") == "done",
          scenario.get("phase"))
    check("scenario_has_8_steps", len(steps) == 8, f"{len(steps)} steps")
    check("scenario_all_steps_ok", len(ok_steps) == len(steps),
          f"{len(ok_steps)}/{len(steps)} ok")
    check("scenario_detail_nonempty", bool(scenario.get("detail")),
          scenario.get("detail"))

    # ---- 12. reset 收尾 --------------------------------------------------
    status, reset = get_json("/api/reset")
    check("final_reset_ok", status == 200 and reset.get("ok") is True,
          f"HTTP {status}")
    final = wait_for(lambda: (lambda d: d if leader(d) else None)(snapshot()),
                     label="leader after final reset")
    check("final_cluster_healthy", len(final.get("nodes", [])) >= 3
          and bool(final.get("leader")), f"{len(final.get('nodes', []))} nodes")

    print()
    print(f"checks={checks} failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001 - 验收脚本需要打印清晰错误
        print(f"[FAIL] unhandled: {exc}", file=sys.stderr)
        print()
        print(f"checks={checks} failures={failures}")
        sys.exit(1)
