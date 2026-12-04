#!/usr/bin/env python3
"""demo/01-gmp 端到端验收脚本（≥60 项）。

用法（真树根目录，服务已启动）：
    ./.build-gmp/demo01_gmp &
    python3 scripts/verify_demo01.py            # 默认 127.0.0.1:30301
    python3 scripts/verify_demo01.py --port 30301 --quick

前置：30201 上的基座 gmp_demo 必须在跑（本脚本只读 /debug/scheduler、/debug/events，
不启动、不重启、不 kill 它）。

验证内容：
  * 静态 UI：字节数、6 个模块卡片、canvas、相对路径；
  * 调度器：/debug/scheduler 的 P/M/G、curves；
  * 三个注入按钮：work / spawn / park；
  * Fiber 实验：100 / 1,000 / 10,000 三档 + 加速比；
  * 6 个原语：mutex/rwmutex/condvar/waitgroup/channel/future；
  * 一键压测 5 场景；
  * 锁对照：sync::Mutex vs std::mutex；
  * 运行时对照：GMP vs bento 同端点压测；
  * 30201 基座实例：pid 一致性、字段 provenance、结构化错误 selftest；
  * 负载变化：注入 work/spawn/park 后 task_runs/events/counters 必须变大；
  * 一键全场景：/api/allscenarios 的锁 + 运行时并排行与参数回显；
  * 错误路径：未知端点 404、非法参数被夹紧。

输出最后一行固定为 `checks=N failures=M`，便于 CI 断言。
"""

import argparse
import json
import sys
import time
import urllib.error
import urllib.request

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

CHECKS = 0
FAILURES = 0
DETAILS = []


def check(name: str, ok: bool, detail: str = "") -> bool:
    global CHECKS, FAILURES
    CHECKS += 1
    if not ok:
        FAILURES += 1
        DETAILS.append(f"FAIL {name}: {detail}")
        print(f"[FAIL] {name}  {detail}")
    else:
        print(f"[ok]   {name}  {detail}")
    return ok


def request(port: int, path: str, method: str = "GET", timeout: float = 15.0):
    url = f"http://127.0.0.1:{port}{path}"
    req = urllib.request.Request(url, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            body = resp.read()
            return resp.status, body
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read()
    except Exception as exc:  # noqa: BLE001 - 验收脚本要如实报告
        return 0, str(exc).encode()


def get_json(port: int, path: str, method: str = "GET", timeout: float = 15.0):
    status, body = request(port, path, method, timeout)
    if status != 200:
        return status, None
    try:
        return status, json.loads(body.decode("utf-8"))
    except Exception:  # noqa: BLE001
        return status, None


def snapshot(port: int):
    _, data = get_json(port, "/api/snapshot")
    return data


def wait_for(port: int, predicate, timeout: float = 30.0, interval: float = 0.4):
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        last = snapshot(port)
        if last is not None and predicate(last):
            return last
        time.sleep(interval)
    return last


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=30301)
    parser.add_argument("--quick", action="store_true",
                        help="跳过 10,000 Fiber 与 5 场景一键压测（快速冒烟）")
    args = parser.parse_args()
    port = args.port

    # ---- 0. 服务可达 ----
    status, health = get_json(port, "/healthz")
    if not check("service.healthz", status == 200 and health and health.get("ok"),
                 f"status={status} body={str(health)[:120]}"):
        print("服务不可达，终止（先启动 ./.build-h70/demo01_gmp）")
        print(f"checks={CHECKS} failures={FAILURES}")
        return 1

    # ---- 0.5 30201 基座实例（只读；本 demo 的外部真实数据来源）----
    status, ext_sched = get_json(30201, "/debug/scheduler", timeout=5.0)
    external_pid = (ext_sched or {}).get("pid") or 0
    check("baseline.30201_up", status == 200 and bool(ext_sched),
          f"status={status} pid={external_pid}")
    status, ext_events = get_json(30201, "/debug/events", timeout=5.0)
    check("baseline.30201_events", status == 200 and bool(ext_events)
          and (ext_events or {}).get("events", {}).get("seq_last", 0) > 0,
          f"status={status} seq={(ext_events or {}).get('events', {}).get('seq_last')}")

    # ---- 1. UI ----
    status, page = request(port, "/")
    text = page.decode("utf-8", "replace")
    check("ui.status", status == 200, f"status={status}")
    check("ui.bytes", len(page) > 5000, f"bytes={len(page)}")
    check("ui.cards", all(k in text for k in ("① 调度器", "② Fiber", "③ sync::Mutex",
                                             "④ ConditionVariable", "⑤ Channel",
                                             "⑥ 双对照")))
    check("ui.canvas", text.count("<canvas") >= 7,
          f"canvas={text.count('<canvas')}")
    check("ui.relative_api", "./api/snapshot" in text and "setInterval(tick, 500)" in text)
    check("ui.baseline_card", all(k in text for k in
                                  ("基座实例 30201", "baseline-error", "一键全场景对照",
                                   "src/baseline_probe.cpp:142")),
          "缺少基座卡/错误块/全场景入口/来源标注")

    # ---- 1.5 /api/baseline：字段必须来自 30201 的两个真实 endpoint ----
    status, baseline = get_json(port, "/api/baseline")
    check("baseline.api", status == 200 and bool(baseline)
          and baseline.get("schema") == "go2cpp.demo01.baseline/1",
          f"status={status} keys={list((baseline or {}).keys())[:8]}")
    baseline = baseline or {}
    check("baseline.external_pid", external_pid > 0
          and baseline.get("external_pid") == external_pid
          and baseline.get("same_process") is False,
          f"api_pid={baseline.get('external_pid')} 30201_pid={external_pid} "
          f"same_process={baseline.get('same_process')}")
    provenance = baseline.get("provenance") or {}
    check("baseline.provenance", provenance.get("event_seq_last") == "/debug/events"
          and provenance.get("processor_count") == "/debug/scheduler"
          and provenance.get("pid") == "/debug/scheduler",
          f"provenance={str(provenance)[:160]}")
    check("baseline.live_fields", (baseline.get("scheduler") or {}).get("processor_count", 0) > 0
          and (baseline.get("events") or {}).get("seq_last", 0) > 0
          and (baseline.get("events") or {}).get("totals", {}).get("park_total", -1) >= 0,
          f"seq={(baseline.get('events') or {}).get('seq_last')} "
          f"park={(baseline.get('events') or {}).get('totals', {}).get('park_total')}")

    # ---- 1.6 结构化错误：坏端点不能白屏，必须有 code/message/endpoint/hint ----
    status, selftest = get_json(port, "/api/baseline/selftest", timeout=5.0)
    err = (selftest or {}).get("error") or {}
    check("baseline.structured_error",
          status == 200 and bool(selftest) and selftest.get("structured") is True
          and selftest.get("ok") is False and bool(err.get("code"))
          and bool(err.get("message")) and err.get("endpoint") == "/debug/scheduler"
          and bool(err.get("hint")),
          f"status={status} error={str(err)[:180]}")

    # ---- 2. 调度器快照 ----
    status, snap = get_json(port, "/api/snapshot")
    check("snapshot.status", status == 200 and snap is not None and snap.get("ok"),
          f"status={status}")
    snap = snap or {}
    sched = snap.get("scheduler") or {}
    check("scheduler.p_count", sched.get("processor_count") == 4,
          f"processor_count={sched.get('processor_count')}")
    check("scheduler.processors", len(snap.get("processors") or []) == 4,
          f"len={len(snap.get('processors') or [])}")
    check("scheduler.machines", len(snap.get("machines") or []) >= 4,
          f"len={len(snap.get('machines') or [])}")
    curves = (sched.get("curves") or {})
    check("scheduler.curves", len(curves.get("runnable") or []) >= 1,
          f"points={len(curves.get('runnable') or [])}")
    check("snapshot.baseline_key", "baseline" in snap and "allscenarios" in snap,
          f"keys={list(snap.keys())[:12]}")
    check("snapshot.worker_count", sched.get("worker_count", 0) >= 4,
          f"worker_count={sched.get('worker_count')}")

    status, dbg = get_json(port, "/debug/scheduler")
    check("debug.scheduler", status == 200 and dbg and dbg.get("ok")
          and "processors" in dbg and "fibers" in dbg,
          f"status={status} keys={list((dbg or {}).keys())[:8]}")

    # ---- 3. 三个注入按钮 ----
    status, work = get_json(port, "/api/scheduler/work?n=200", "POST")
    check("inject.work", status == 200 and work and work.get("accepted") == 200,
          f"status={status} body={str(work)[:120]}")
    status, spawn = get_json(port, "/api/spawn?n=20&ms=5", "POST")
    check("inject.spawn", status == 200 and spawn and spawn.get("accepted") == 20,
          f"status={status}")
    status, park = get_json(port, "/api/park?n=20&ms=20", "POST")
    check("inject.park", status == 200 and park and park.get("accepted") == 20,
          f"status={status}")

    # ---- 3.5 真实数据必须随负载变化（不是写死的常量）----
    before = snapshot(port) or {}
    before_sched = before.get("scheduler") or {}
    before_runs = (before_sched.get("metrics") or {}).get("task_runs", 0)
    before_started = (before_sched.get("events") or {}).get("started", 0)
    before_submitted = (before.get("counters") or {}).get("work_submitted", 0)
    get_json(port, "/api/scheduler/work?n=800", "POST")
    get_json(port, "/api/spawn?n=40&ms=10", "POST")
    get_json(port, "/api/park?n=40&ms=40", "POST")
    time.sleep(1.2)
    after = snapshot(port) or {}
    after_sched = after.get("scheduler") or {}
    after_runs = (after_sched.get("metrics") or {}).get("task_runs", 0)
    after_started = (after_sched.get("events") or {}).get("started", 0)
    after_submitted = (after.get("counters") or {}).get("work_submitted", 0)
    check("data.change.task_runs", after_runs > before_runs,
          f"before={before_runs} after={after_runs}")
    check("data.change.events", after_started > before_started,
          f"before={before_started} after={after_started}")
    check("data.change.counters", after_submitted > before_submitted,
          f"before={before_submitted} after={after_submitted}")

    # ---- 4. Fiber 实验：100 ----
    # 先等上一次实验结束，再以「启动前 last.at」为水位线等待新结果：
    # 否则历史表/旧 last 会让检查读到上一档的数字（H80 实测过的竞态）。
    def fiber_idle(timeout: float = 120.0) -> None:
        wait_for(port, lambda s: not (s.get("fiber") or {}).get("running"),
                 timeout=timeout)

    def start_fiber(query: str):
        fiber_idle()
        before_at = (((snapshot(port) or {}).get("fiber") or {}).get("last") or {}).get("at")
        status, body = get_json(port, "/api/fiber?" + query, "POST")
        if not (body and body.get("accepted")):
            # busy 窗口（上一个实验刚结束）：等 0.5s 再试一次
            time.sleep(0.5)
            fiber_idle()
            before_at = (((snapshot(port) or {}).get("fiber") or {}).get("last") or {}).get("at")
            status, body = get_json(port, "/api/fiber?" + query, "POST")
        return status, body, before_at

    status, fiber, before_at = start_fiber("n=100&mode=io&sleep=3&work=500")
    check("fiber.100.accepted", status == 200 and fiber and fiber.get("ok"),
          f"status={status} body={str(fiber)[:120]}")
    snap = wait_for(port,
                    lambda s, at=before_at: (((s.get("fiber") or {}).get("last") or {}).get("at") != at)
                    and not (s.get("fiber") or {}).get("running"),
                    timeout=60)
    fiber_state = (snap or {}).get("fiber") or {}
    last = fiber_state.get("last") or {}
    check("fiber.100.completed", last.get("n") == 100 and
          (last.get("completed") or 0) == 100,
          f"n={last.get('n')} completed={last.get('completed')} at={last.get('at')}")
    check("fiber.100.speedup", (last.get("speedup") or 0) > 1.0,
          f"speedup={last.get('speedup')} wall={last.get('wall_ms')}ms")

    # ---- 5. Fiber 实验：1,000（cpu 模式，验证 P 上限）----
    status, fiber, before_at = start_fiber("n=1000&mode=cpu&sleep=0&work=20000")
    check("fiber.1000.accepted", status == 200 and fiber and fiber.get("ok"),
          f"status={status} body={str(fiber)[:120]}")
    snap = wait_for(port,
                    lambda s, at=before_at: (((s.get("fiber") or {}).get("last") or {}).get("at") != at)
                    and (s.get("fiber") or {}).get("last", {}).get("n") == 1000
                    and not (s.get("fiber") or {}).get("running"),
                    timeout=120)
    last = ((snap or {}).get("fiber") or {}).get("last") or {}
    check("fiber.1000.completed", (last.get("completed") or 0) == 1000,
          f"completed={last.get('completed')} wall={last.get('wall_ms')}ms")
    check("fiber.1000.bounded", 0.2 <= (last.get("speedup") or 0) <= 12.0,
          f"speedup={last.get('speedup')}")

    # ---- 6. Fiber 实验：10,000 ----
    if not args.quick:
        status, fiber, before_at = start_fiber("n=10000&mode=io&sleep=1&work=100")
        check("fiber.10000.accepted", status == 200 and fiber and fiber.get("ok"),
              f"status={status} body={str(fiber)[:120]}")
        snap = wait_for(port,
                        lambda s, at=before_at: (((s.get("fiber") or {}).get("last") or {}).get("at") != at)
                        and (s.get("fiber") or {}).get("last", {}).get("n") == 10000
                        and not (s.get("fiber") or {}).get("running"),
                        timeout=240)
        last = ((snap or {}).get("fiber") or {}).get("last") or {}
        check("fiber.10000.completed", (last.get("completed") or 0) == 10000,
              f"completed={last.get('completed')} wall={last.get('wall_ms')}ms "
              f"peak={((snap or {}).get('fiber') or {}).get('peak_inflight')}")
        check("fiber.10000.speedup", (last.get("speedup") or 0) > 5.0,
              f"speedup={last.get('speedup')}")

    # ---- 7. 六个原语 ----
    primitives = ["mutex", "rwmutex", "condvar", "waitgroup", "channel", "future"]
    for key in primitives:
        status, body = get_json(
            port, f"/api/primitive?key={key}&n=600&concurrency=4", "POST")
        if not check(f"primitive.{key}.accepted",
                     status == 200 and body and body.get("ok"),
                     f"status={status} body={str(body)[:100]}"):
            continue
        snap = wait_for(
            port,
            lambda s, k=key: any(
                item.get("key") == k and not item.get("running")
                for item in ((s.get("primitives") or {}).get("items") or [])),
            timeout=30)
        items = ((snap or {}).get("primitives") or {}).get("items") or []
        item = next((i for i in items if i.get("key") == key), {})
        check(f"primitive.{key}.ops", (item.get("ops") or 0) > 0,
              f"ops={item.get('ops')} timeouts={item.get('timeouts')}")

    # ---- 8. 一键压测 ----
    if not args.quick:
        status, body = get_json(port, "/api/preset", "POST")
        check("preset.accepted", status == 200 and body and body.get("ok"),
              f"status={status}")
        snap = wait_for(port,
                        lambda s: (((s.get("primitives") or {}).get("preset") or {})
                                   .get("done") == 5),
                        timeout=90)
        preset = ((snap or {}).get("primitives") or {}).get("preset") or {}
        check("preset.done", preset.get("done") == 5, f"done={preset.get('done')}")

    # ---- 9. 锁对照 ----
    status, body = get_json(port, "/api/lockcompare?n=500&concurrency=4", "POST")
    check("lockcompare.accepted", status == 200 and body and body.get("ok"),
          f"status={status} body={str(body)[:120]}")
    snap = wait_for(port, lambda s: ((s.get("lockcompare") or {}).get("last") or {}).get("n") == 500,
                    timeout=30)
    cmp_last = ((snap or {}).get("lockcompare") or {}).get("last") or {}
    sync_side = cmp_last.get("sync_mutex") or {}
    std_side = cmp_last.get("std_mutex") or {}
    check("lockcompare.sync_completed", (sync_side.get("completed") or 0) > 0,
          f"completed={sync_side.get('completed')} p50={sync_side.get('p50_us')}us")
    if not std_side.get("thread_leaked"):
        check("lockcompare.std_latency", (std_side.get("p50_us") or 0) > 0,
              f"std_p50={std_side.get('p50_us')}us")
    check("lockcompare.verdict", bool(cmp_last.get("verdict")),
          f"std_leaked={std_side.get('thread_leaked')} "
          f"verdict={str(cmp_last.get('verdict'))[:80]}")

    # ---- 10. 运行时对照 ----
    status, body = get_json(
        port, "/api/bench?conc=8&n=32&kind=io&ms=5&work=500", "POST")
    check("bench.accepted", status == 200 and body and body.get("ok"),
          f"status={status} body={str(body)[:160]}")
    snap = wait_for(port,
                    lambda s: ((((s.get("bench") or {}).get("current") or {})
                                .get("gmp") or {}).get("done") or 0) >= 32,
                    timeout=60)
    bench = (snap or {}).get("bench") or {}
    current = bench.get("current") or {}
    gmp = current.get("gmp") or {}
    bento = current.get("bento") or {}
    check("bench.gmp_done", (gmp.get("done") or 0) >= 32,
          f"done={gmp.get('done')} ok={gmp.get('ok')}")
    check("bench.bento_done", (bento.get("done") or 0) >= 32,
          f"done={bento.get('done')} ok={bento.get('ok')}")
    check("bench.latency_fields",
          "p50_ms" in (gmp.get("latency") or {})
          and "p99_ms" in (gmp.get("latency") or {})
          and "p999_ms" in (gmp.get("latency") or {}),
          f"gmp_latency={json.dumps(gmp.get('latency') or {}, ensure_ascii=False)[:150]}")
    check("bench.runtime_labels",
          bool(gmp.get("runtime")) and bool(bento.get("runtime")),
          f"gmp={gmp.get('runtime')} bento={bento.get('runtime')}")

    # ---- 10.5 一键全场景对照（锁 + 双运行时，参数可复算）----
    status, body = get_json(
        port,
        "/api/allscenarios?lock_n=100&lock_conc=4&bench_n=8&bench_conc=4"
        "&bench_ms=2&bench_work=100",
        "POST", timeout=20.0)
    check("scenario.accepted", status == 200 and body and body.get("ok"),
          f"status={status} body={str(body)[:140]}")
    snap = wait_for(port,
                    lambda s: (not ((s.get("allscenarios") or {}).get("running")))
                    and len(((s.get("allscenarios") or {}).get("rows")) or []) >= 4,
                    timeout=120)
    scen = (snap or {}).get("allscenarios") or {}
    rows = scen.get("rows") or []
    check("scenario.rows", len(rows) >= 4, f"rows={len(rows)}")
    check("scenario.groups",
          any(r.get("group") == "lock" for r in rows)
          and any(r.get("group") == "bench" for r in rows),
          f"groups={sorted({r.get('group') for r in rows})}")
    check("scenario.row_fields",
          all(("left" in r and "right" in r and r.get("unit") and r.get("metric"))
              for r in rows),
          f"sample={str(rows[:1])[:160]}")
    check("scenario.params_echo",
          (scen.get("params") or {}).get("lock_n") == 100
          and (scen.get("params") or {}).get("bench_n") == 8,
          f"params={scen.get('params')}")

    # ---- 11. 错误路径 ----
    status, _ = request(port, "/api/no-such-endpoint")
    check("http.404", status == 404, f"status={status}")
    status, body = get_json(port, "/api/spawn?n=99999999", "POST")
    check("params.clamped", status == 200 and body and body.get("accepted") == 5000,
          f"accepted={body.get('accepted') if body else None}")

    # ---- 12. 历史与曲线 ----
    snap = snapshot(port) or {}
    fiber_state = snap.get("fiber") or {}
    check("snapshot.fiber_history", len(fiber_state.get("history") or []) >= 2,
          f"history={len(fiber_state.get('history') or [])}")
    bench_history = (snap.get("bench") or {}).get("history") or []
    check("snapshot.bench_history", len(bench_history) >= 1,
          f"history={len(bench_history)}")

    print()
    for line in DETAILS:
        print(line)
    print(f"checks={CHECKS} failures={FAILURES}")
    return 0 if FAILURES == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
