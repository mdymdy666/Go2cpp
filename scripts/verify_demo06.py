#!/usr/bin/env python3
"""验收 demo 06（网络 + 存储演示台，端口 30306）。

前置：demo06_netstorage 已启动 ——
    cd /UserData/CodexWorkSpace/Go2cpp
    LD_LIBRARY_PATH=.build-demo06/go2cpp ./.build-demo06/demo06_netstorage
默认 UI 在 http://127.0.0.1:30306/ 。

覆盖：
  1. UI 首屏 > 5 KB 且包含 6 张卡片的关键控件；
  2. /healthz 与 /api/state 是真实 JSON；
  3. HTTP/1.1 并发矩阵（1/10/50/100 × keep-alive/close）：完成数、成功率、
     P50/P99、直方图、keep-alive 与 close 的对比、请求日志；
  4. HTTP/2 内存回环：两侧请求数、线上字节、头压缩收益；
  5. epoll 探针：真实 IOBackend 的 waits/ready 计数；
  6. SQLite：1 万条事务 vs 逐条、加速比、WAL 字节、PRAGMA、分页查询；
  7. KV：写入/读取/遍历/Flush、SSTable 计数；
  8. 只读护栏：30080 写语义路径、自身 30306 被拒绝；
  9. /api/reset 清空。

输出固定以 `checks=N failures=0` 结尾；任一失败以非零退出码结束。

用法：
    python3 scripts/verify_demo06.py
    DEMO06_BASE=http://127.0.0.1:30306 python3 scripts/verify_demo06.py
"""

import json
import os
import sys
import time
import urllib.error
import urllib.request

BASE = os.environ.get("DEMO06_BASE", "http://127.0.0.1:30306").rstrip("/")
checks = 0
failures = 0


def check(name, cond, detail=""):
    """记录一条检查；cond 为 False 时 failures+1。"""
    global checks, failures
    checks += 1
    if cond:
        print(f"  ok   {name}")
    else:
        failures += 1
        print(f"  FAIL {name}  {detail}")


def fetch(path, timeout=30):
    """GET 并返回 (status, text)；网络异常返回 (0, 错误文本)。"""
    try:
        with urllib.request.urlopen(BASE + path, timeout=timeout) as resp:
            return resp.status, resp.read().decode("utf-8", "replace")
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read().decode("utf-8", "replace")
    except Exception as exc:  # noqa: BLE001
        return 0, str(exc)


def fetch_json(path, timeout=30):
    """GET 并解析 JSON；失败返回 (status, None, 原文)。"""
    status, body = fetch(path, timeout)
    try:
        return status, json.loads(body), body
    except json.JSONDecodeError:
        return status, None, body


def wait_done(timeout=90.0):
    """轮询 /api/state 直到 busy=false 且 stage=done。返回最后一次 JSON。"""
    deadline = time.time() + timeout
    last = None
    while time.time() < deadline:
        status, data, _ = fetch_json("/api/state")
        if status == 200 and isinstance(data, dict):
            last = data
            if not data.get("busy") and data.get("stage") in ("done", "idle"):
                return data
        time.sleep(0.25)
    return last


def main() -> int:
    status, _ = fetch("/healthz", timeout=5)
    if status != 200:
        print(f"demo06 未启动（{BASE}/healthz 返回 {status}）："
              "请先运行 ./.build-demo06/demo06_netstorage")
        return 2

    print("[1] UI 首屏")
    status, html = fetch("/")
    html_bytes = len(html.encode("utf-8"))
    check("GET / = 200", status == 200, str(status))
    check("GET / 字节数 > 5000", html_bytes > 5000, str(html_bytes))
    for token in ("HTTP/1.1 并发矩阵", "HTTP/2 vs HTTP/1.1", "epoll IO 多路复用",
                  "SQLite 事务 + 索引", "自研 KV 引擎", "公网只读探针",
                  "canvas", "./api/state", "./api/run-all",
                  "数据来源", "h2Streams", "kvStages", "explainNone",
                  "一键全跑汇总表"):
        check(f"页面包含 {token}", token in html)
    check("页面给出 6 处 file:line 来源标注", html.count('class="src"') >= 6,
          str(html.count('class="src"')))

    print("[2] 健康检查与状态 JSON")
    status, health, raw = fetch_json("/healthz")
    check("GET /healthz = 200", status == 200, str(status))
    check("healthz.demo = 06-network-storage",
          isinstance(health, dict) and health.get("demo") == "06-network-storage",
          raw[:120])
    status, state, raw = fetch_json("/api/state")
    check("GET /api/state = 200", status == 200, str(status))
    check("state 是合法 JSON 对象", isinstance(state, dict), raw[:120])
    check("state.ok = true", isinstance(state, dict) and state.get("ok") is True)
    for key in ("net", "h2", "io", "sqlite", "kv", "pub", "steps"):
        check(f"state 含 {key}", isinstance(state, dict) and key in state)

    print("[3] HTTP/1.1 并发矩阵（1/10/50/100）")
    for r in ("/api/reset",):
        fetch(r)
    status, started, raw = fetch_json(
        "/api/net/run?concs=1,10,50,100&count=40&timeout=2000&retry=0")
    check("启动压测 = 200", status == 200, str(status))
    check("started=true", isinstance(started, dict) and started.get("ok") is True,
          raw[:120])
    final = wait_done(90)
    check("压测在 60s 内结束", final is not None and not final.get("busy"))
    cells = (final or {}).get("net", {}).get("cells", [])
    check("矩阵 8 行（4 并发 × 2 模式）", len(cells) == 8, str(len(cells)))
    modes = {(c.get("conc"), c.get("mode")) for c in cells}
    check("包含 1/10/50/100 与 keepalive/close",
          modes == {(c, m) for c in (1, 10, 50, 100) for m in ("keepalive", "close")},
          str(sorted(modes)))
    all_done = all(c.get("stats", {}).get("done") == 40 for c in cells)
    check("每格完成 40 条", all_done,
          str([c.get("stats", {}).get("done") for c in cells]))
    all_ok = all(c.get("stats", {}).get("fail") == 0 for c in cells)
    check("每格失败 0 条", all_ok,
          str([c.get("stats", {}).get("fail") for c in cells]))
    p50s = [c.get("stats", {}).get("p50_ms", 0) for c in cells]
    p99s = [c.get("stats", {}).get("p99_ms", 0) for c in cells]
    check("所有格 P50 > 0", all(p > 0 for p in p50s), str(p50s))
    check("所有格 P99 >= P50", all(p99 >= p50 for p50, p99 in zip(p50s, p99s)),
          f"p50={p50s} p99={p99s}")
    hist = cells[0].get("stats", {}).get("histogram", []) if cells else []
    check("直方图 25 桶", len(hist) == 25, str(len(hist)))
    ka10 = next((c["stats"]["p50_ms"] for c in cells
                 if c["conc"] == 10 and c["mode"] == "keepalive"), None)
    cl10 = next((c["stats"]["p50_ms"] for c in cells
                 if c["conc"] == 10 and c["mode"] == "close"), None)
    check("并发 10：keep-alive P50 < close P50",
          ka10 is not None and cl10 is not None and ka10 < cl10,
          f"keepalive={ka10} close={cl10}")
    status, logs, raw = fetch_json("/api/logs")
    entries = logs.get("logs", []) if isinstance(logs, dict) else []
    check("请求日志非空且 <= 100", 0 < len(entries) <= 100, str(len(entries)))
    check("日志含真实状态码 200",
          bool(entries) and entries[0].get("status") == 200,
          str(entries[:1]))
    check("日志条目标记 ok=true", bool(entries) and entries[0].get("ok") is True)

    print("[4] HTTP/2 内存回环")
    status, started, raw = fetch_json("/api/h2/run?count=120")
    check("启动 HTTP/2 对比 = 200", status == 200, str(status))
    final = wait_done(60)
    h2 = (final or {}).get("h2", {})
    check("HTTP/2 对比 ok=true", h2.get("ok") is True, str(h2.get("error")))
    check("HTTP/2 完成 120 条", h2.get("h2", {}).get("done") == 120,
          str(h2.get("h2", {}).get("done")))
    check("HTTP/1.1 对照完成 120 条", h2.get("h1", {}).get("done") == 120,
          str(h2.get("h1", {}).get("done")))
    check("HTTP/2 线上字节 > 0", h2.get("h2_bytes", 0) > 0,
          str(h2.get("h2_bytes")))
    check("头压缩收益 > 1", h2.get("hpack_ratio", 0) > 1.0,
          str(h2.get("hpack_ratio")))
    check("多路复用实验 ok", h2.get("mux_ok") is True, str(h2.get("mux_note")))
    check("多路复用流数 = 8", h2.get("mux_streams") == 8,
          str(h2.get("mux_streams")))
    check("HTTP/1.1 快请求完成 > HTTP/2 快流",
          h2.get("mux_h1_fast_avg_ms", 0) > h2.get("mux_h2_fast_avg_ms", 0),
          f"h1={h2.get('mux_h1_fast_avg_ms')} h2={h2.get('mux_h2_fast_avg_ms')}")
    check("多路复用提速 > 1x", h2.get("mux_speedup", 0) > 1.0,
          str(h2.get("mux_speedup")))
    check("多路复用线上字节 > 0", h2.get("mux_h2_bytes", 0) > 0,
          str(h2.get("mux_h2_bytes")))
    check("多路复用结论非空", bool(h2.get("mux_note")), str(h2.get("mux_note")))

    print("[5] epoll IO 多路复用探针")
    status, started, raw = fetch_json("/api/io/run?rounds=60")
    check("启动 epoll 探针 = 200", status == 200, str(status))
    final = wait_done(60)
    io = (final or {}).get("io", {})
    check("epoll 探针 ok=true", io.get("ok") is True, str(io.get("error")))
    check("后端名 = epoll", io.get("backend") == "epoll", str(io.get("backend")))
    check("wait 次数 = 60", io.get("waits") == 60, str(io.get("waits")))
    check("就绪事件 > 0", io.get("ready_events", 0) > 0,
          str(io.get("ready_events")))
    check("无超时", io.get("timeouts") == 0, str(io.get("timeouts")))

    print("[6] SQLite：1 万条事务 vs 逐条 + WAL")
    status, started, raw = fetch_json("/api/sqlite/run?rows=10000")
    check("启动 SQLite 基准 = 200", status == 200, str(status))
    final = wait_done(120)
    sq = (final or {}).get("sqlite", {})
    check("SQLite ok=true", sq.get("ok") is True, str(sq.get("error")))
    check("事务耗时 > 0", sq.get("tx_ms", 0) > 0, str(sq.get("tx_ms")))
    check("逐条耗时 > 事务耗时", sq.get("per_row_ms", 0) > sq.get("tx_ms", 0),
          f"tx={sq.get('tx_ms')} row={sq.get('per_row_ms')}")
    check("加速比 > 1", sq.get("speedup", 0) > 1.0, str(sq.get("speedup")))
    check("WAL 字节 > 0", sq.get("wal_bytes", 0) > 0, str(sq.get("wal_bytes")))
    check("journal_mode = wal", str(sq.get("journal_mode")).lower() == "wal",
          str(sq.get("journal_mode")))
    check("表内行数 = 20000", sq.get("total_rows") == 20000,
          str(sq.get("total_rows")))
    check("页大小 > 0", sq.get("page_size", 0) > 0, str(sq.get("page_size")))
    status, state2, raw = fetch_json("/api/sqlite/page?offset=0&limit=5")
    page = ((state2 or {}).get("sqlite", {}) or {}).get("page", [])
    check("分页查询返回 5 行", len(page) == 5, str(len(page)))
    check("分页总数为 20000",
          ((state2 or {}).get("sqlite", {}) or {}).get("page_total") == 20000,
          str(((state2 or {}).get("sqlite", {}) or {}).get("page_total")))
    check("索引实验 ok", sq.get("index_ok") is True, str(sq.get("index_error")))
    check("索引实验跑了 30 次", sq.get("index_runs") == 30,
          str(sq.get("index_runs")))
    check("无索引 P50 > 有索引 P50",
          sq.get("index_none_p50_ms", 0) > sq.get("index_with_p50_ms", 0),
          f"none={sq.get('index_none_p50_ms')} with={sq.get('index_with_p50_ms')}")
    check("索引提速 > 1x", sq.get("index_speedup", 0) > 1.0,
          str(sq.get("index_speedup")))
    check("建索引耗时 > 0", sq.get("index_build_ms", 0) > 0,
          str(sq.get("index_build_ms")))
    check("无索引 EXPLAIN 是全表扫描",
          "SCAN" in str(sq.get("explain_none", "")).upper(),
          str(sq.get("explain_none")))
    check("有索引 EXPLAIN 走索引",
          "INDEX" in str(sq.get("explain_with", "")).upper(),
          str(sq.get("explain_with")))
    check("有索引 EXPLAIN 含 COVERING",
          "COVERING" in str(sq.get("explain_with", "")).upper(),
          str(sq.get("explain_with")))

    print("[7] 自研 KV 引擎")
    status, started, raw = fetch_json("/api/kv/run?keys=5000")
    check("启动 KV 基准 = 200", status == 200, str(status))
    final = wait_done(90)
    kv = (final or {}).get("kv", {})
    check("KV ok=true", kv.get("ok") is True, str(kv.get("error")))
    check("写入 5000 键", kv.get("written") == 5000, str(kv.get("written")))
    check("随机读全部命中", kv.get("misses") == 0 and kv.get("hits", 0) > 0,
          f"hits={kv.get('hits')} misses={kv.get('misses')}")
    check("遍历条数 > 0", kv.get("scanned", 0) > 0, str(kv.get("scanned")))
    check("SSTable 段数 >= 1", kv.get("sstable_count", 0) >= 1,
          str(kv.get("sstable_count")))
    stages = kv.get("stages", [])
    check("Compaction 阶段快照 4 条", len(stages) == 4, str(len(stages)))
    check("阶段名齐全",
          [s.get("name") for s in stages] ==
          ["write", "flush", "extra-write", "final-flush"],
          str([s.get("name") for s in stages]))
    check("追加写入 > 0", kv.get("written_extra", 0) > 0,
          str(kv.get("written_extra")))
    check("自动 Compaction 触发 > 0 次", kv.get("compactions", 0) > 0,
          str(kv.get("compactions")))
    check("Compaction 次数随阶段不减",
          all(stages[i].get("compactions", 0) <= stages[i + 1].get("compactions", 0)
              for i in range(len(stages) - 1)),
          str([s.get("compactions") for s in stages]))
    check("KV 目录字节 > 0", kv.get("dir_bytes", 0) > 0,
          str(kv.get("dir_bytes")))

    print("[8] 只读护栏")
    status, _, raw = fetch_json("/api/net/run?url=http://127.0.0.1:30080/publish")
    check("30080 写语义路径被拒(400)", status == 400, str(status))
    status, _, raw = fetch_json("/api/net/run?url=http://127.0.0.1:30306/healthz")
    check("自压测 30306 被拒(400)", status == 400, str(status))
    status, _, raw = fetch_json("/api/net/run?url=https://example.com/")
    check("非 http:// 被拒(400)", status == 400, str(status))

    print("[9] 公网只读探针（可选，失败不伪造）")
    status, started, raw = fetch_json("/api/pub/run")
    check("启动公网探针 = 200", status == 200, str(status))
    final = wait_done(30)
    pub = (final or {}).get("pub", {})
    reachable = pub.get("ok") is True
    has_explanation = bool(pub.get("note") or pub.get("error"))
    check("公网探针要么可达、要么有明确原因", reachable or has_explanation,
          str(pub))
    if reachable:
        check("公网连接延迟 > 0", pub.get("connect_ms", 0) > 0,
              str(pub.get("connect_ms")))
        check("TLS 探测有结论（成功或明确原因）",
              pub.get("tls_ok") is True or bool(pub.get("tls_error")),
              str(pub))
        if pub.get("tls_ok") is True:
            check("TLS 握手耗时 > 0", pub.get("tls_ms", 0) > 0,
                  str(pub.get("tls_ms")))
            check("TLS 记录版本是 0x03xx",
                  "0x03" in str(pub.get("tls_version", "")),
                  str(pub.get("tls_version")))
            check("TLS 探测后如实说明不做 https GET",
                  "https GET" in str(pub.get("note", "")), str(pub.get("note")))

    print("[10] 一键全跑汇总表")
    status, started, raw = fetch_json(
        "/api/run-all?concs=1,10,50,100&count=20&timeout=2000")
    check("启动一键全跑 = 200", status == 200, str(status))
    final = wait_done(150)
    steps = (final or {}).get("steps", [])
    check("汇总表 5 步", len(steps) == 5, str(len(steps)))
    check("每步都有 key 数字", all(bool(s.get("detail")) for s in steps),
          str([s.get("detail") for s in steps]))
    check("每步耗时 > 0", all(s.get("ms", 0) > 0 for s in steps),
          str([s.get("ms") for s in steps]))
    check("一键全跑结束 stage=done", (final or {}).get("stage") == "done",
          str((final or {}).get("stage")))

    print("[11] 清空")
    status, data, raw = fetch_json("/api/reset")
    check("reset = 200", status == 200, str(status))
    check("reset ok=true", isinstance(data, dict) and data.get("ok") is True)
    status, after, raw = fetch_json("/api/state")
    check("reset 后 net.cells 为空",
          (after or {}).get("net", {}).get("cells", []) == [])
    status, logs, raw = fetch_json("/api/logs")
    check("reset 后日志清空", (logs or {}).get("logs") == [])

    print()
    print(f"checks={checks} failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
