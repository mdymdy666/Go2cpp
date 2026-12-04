#!/usr/bin/env python3
"""demo 04（P2P 公网穿透实验台，端口 30304）的端到端验收脚本。

用法（真树根目录下）：

    python3 scripts/verify_demo04.py

默认行为：
  1. 若 127.0.0.1:30304 没有监听，自动拉起
     `<repo>/.build-gmp/demo-04-p2p/demo04_p2p`（可执行文件不存在时回退到
     `<repo>/.build-gmp/demo04_p2p`），跑完自动发 SIGTERM 并等待退出；
  2. 若端口已被占用，直接验证现有服务（并打印「复用已有服务」提示）；
  3. 先 /api/reset，再逐卡运行并检查真实结果，最后跑一次 /api/run_all。

常用参数：
    --binary PATH     指定可执行文件
    --base-url URL    指定服务地址（不再自动拉起）
    --keep            验证完不杀自己拉起的进程（调试用）
    --skip-probe      跳过生产端口只读探测（外网不可达时使用）

输出：最后一行固定为 `checks=<N> failures=<M>`，退出码 0 表示全过。
"""

from __future__ import annotations

import argparse
import json
import re
import signal
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BINARIES = [
    ROOT / ".build-gmp" / "demo-04-p2p" / "demo04_p2p",
    ROOT / ".build-gmp" / "demo04_p2p",
]

checks = 0
failures = 0
fail_lines: list[str] = []

ENDPOINT_RE = re.compile(r"^(\[[0-9a-fA-F:]+\]|[0-9.]+):[0-9]+$")


def check(name: str, ok: bool, detail: str = "") -> bool:
    global checks, failures
    checks += 1
    if ok:
        print(f"[PASS] {name}")
    else:
        failures += 1
        fail_lines.append(f"{name}: {detail}")
        print(f"[FAIL] {name} {detail}")
    return ok


def http_get(url: str, timeout: float = 10.0) -> tuple[int, bytes]:
    request = urllib.request.Request(url, headers={"Cache-Control": "no-cache"})
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return response.status, response.read()
    except urllib.error.HTTPError as error:
        return error.code, error.read()
    except Exception as error:  # 连接失败等
        return 0, str(error).encode("utf-8", "replace")


def get_json(url: str, timeout: float = 10.0) -> tuple[int, dict | None]:
    status, body = http_get(url, timeout)
    try:
        return status, json.loads(body.decode("utf-8"))
    except Exception:
        return status, None


def wait_ready(base: str, timeout: float = 15.0) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        status, body = http_get(base + "/health", timeout=1.0)
        if status == 200 and b"ok" in body:
            return True
        time.sleep(0.2)
    return False


def wait_state(base: str, predicate, timeout: float = 30.0) -> dict | None:
    deadline = time.time() + timeout
    last: dict | None = None
    while time.time() < deadline:
        status, state = get_json(base + "/api/state", timeout=3.0)
        if status == 200 and state:
            last = state
            if predicate(state):
                return state
        time.sleep(0.2)
    return last


def card_of(state: dict | None, card_id: str) -> dict | None:
    if not state:
        return None
    for card in state.get("cards", []):
        if card.get("id") == card_id:
            return card
    return None


def metrics(card: dict | None) -> dict[str, str]:
    if not card:
        return {}
    return {item.get("key", ""): item.get("value", "") for item in card.get("metrics", [])}


def run_card(base: str, card_id: str, timeout: float = 30.0) -> dict | None:
    status, body = get_json(f"{base}/api/run?card={card_id}", timeout=5.0)
    if status != 200 or not body or not body.get("ok"):
        return None
    state = wait_state(
        base,
        lambda s: (card_of(s, card_id) or {}).get("status") in ("done", "error"),
        timeout=timeout,
    )
    return card_of(state, card_id)


def pick_binary(explicit: str | None) -> Path | None:
    if explicit:
        path = Path(explicit)
        return path if path.is_file() else None
    for candidate in DEFAULT_BINARIES:
        if candidate.is_file():
            return candidate
    return None


def port_alive(base: str) -> bool:
    status, _ = http_get(base + "/health", timeout=0.6)
    return status == 200


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", default=None)
    parser.add_argument("--base-url", default=None)
    parser.add_argument("--keep", action="store_true")
    parser.add_argument("--skip-probe", action="store_true")
    args = parser.parse_args()

    started: subprocess.Popen | None = None
    log_file = None
    base = args.base_url or "http://127.0.0.1:30304"

    try:
        if args.base_url is None and port_alive(base):
            print(f"[INFO] 复用已在运行的服务 {base}")
        elif args.base_url is not None:
            if not wait_ready(base, timeout=5.0):
                print(f"[ERROR] 指定服务不可用: {base}", file=sys.stderr)
                return 2
            print(f"[INFO] 验证指定服务 {base}")
        else:
            binary = pick_binary(args.binary)
            if binary is None:
                print("[ERROR] 找不到 demo04_p2p 可执行文件，请先编译：\n"
                      "  cmake --build .build-gmp --target demo04_p2p -j4",
                      file=sys.stderr)
                return 2
            log_path = Path("/tmp/demo04_verify.log")
            log_file = open(log_path, "w", encoding="utf-8")
            print(f"[INFO] 自动拉起 {binary}")
            started = subprocess.Popen(
                [str(binary)],
                cwd=str(ROOT),
                stdout=log_file,
                stderr=subprocess.STDOUT,
                start_new_session=True,
            )
            if not wait_ready(base, timeout=15.0):
                print(f"[ERROR] 服务启动失败，日志: {log_path}", file=sys.stderr)
                return 2
            print(f"[INFO] 服务已就绪 pid={started.pid}")

        # ---- 0. 等空闲并清空上次结果 --------------------------------------
        state = wait_state(base, lambda s: not s.get("busy"), timeout=30.0)
        check("服务空闲可接受新任务", bool(state) and not state.get("busy"),
              f"busy={state.get('busy') if state else None}")
        status, body = http_get(base + "/api/reset")
        check("GET /api/reset 返回 200", status == 200, f"status={status}")
        state = wait_state(base, lambda s: all(
            c.get("status") == "idle" for c in s.get("cards", [])), timeout=5.0)
        check("重置后 6 张卡均为 idle",
              bool(state) and all(c.get("status") == "idle" for c in state["cards"]),
              f"statuses={[c.get('status') for c in (state or {}).get('cards', [])]}")

        # ---- 1. 首页与静态内容 --------------------------------------------
        status, page = http_get(base + "/", timeout=5.0)
        page_text = page.decode("utf-8", "replace")
        check("GET / 返回 200", status == 200, f"status={status}")
        check("首页 > 5000 字节（暗色仪表盘不白屏）", len(page) > 5000, f"bytes={len(page)}")
        check("首页包含 P2P 标题与暗色变量",
              "P2P 公网穿透实验台" in page_text and "--bg" in page_text
              and "500ms" in page_text, "缺少标题/暗色 CSS/500ms 文案")
        check("首页包含 6 张卡的固定顺序",
              'CARD_ORDER = ["stun", "candidates", "punch", "turn", "nat", "netinfo"]'
              in page_text, "CARD_ORDER 缺失")
        check("首页包含「一键全跑汇总」表（场景/结果/耗时）",
              "一键全跑汇总" in page_text and "runsum-body" in page_text
              and ">耗时<" in page_text, "缺少 runsum 汇总表")
        status, prefix_page = http_get(base + "/demo/04/", timeout=5.0)
        check("公网前缀 /demo/04/ 返回同一页面", status == 200 and len(prefix_page) > 5000,
              f"status={status} bytes={len(prefix_page)}")
        status, prefix_state = get_json(base + "/demo/04/api/state", timeout=5.0)
        check("公网前缀 /demo/04/api/state 返回 JSON",
              status == 200 and bool(prefix_state and prefix_state.get("ok")),
              f"status={status}")

        # ---- 2. 状态 JSON 与错误路径 --------------------------------------
        status, state = get_json(base + "/api/state", timeout=5.0)
        check("GET /api/state 返回合法 JSON", status == 200 and bool(state and state.get("ok")),
              f"status={status}")
        cards = (state or {}).get("cards", [])
        check("状态 JSON 包含 6 张卡", len(cards) == 6, f"cards={len(cards)}")
        check("状态 JSON 带 500ms 刷新端口字段",
              (state or {}).get("port") == 30304, f"port={(state or {}).get('port')}")
        status, _ = http_get(base + "/api/nope", timeout=3.0)
        check("未知 API 路径返回 404", status == 404, f"status={status}")
        status, body = get_json(base + "/api/run?card=bogus", timeout=3.0)
        check("非法卡片返回 400 + JSON 错误",
              status == 400 and bool(body and body.get("ok") is False),
              f"status={status} body={body}")

        # ---- 3. STUN 卡 ---------------------------------------------------
        card = run_card(base, "stun")
        stun_metrics = metrics(card)
        check("STUN 卡运行完成", bool(card) and card.get("status") == "done",
              f"status={(card or {}).get('status')} error={(card or {}).get('error')}")
        local_mapped = stun_metrics.get("本机映射", "")
        check("STUN 映射地址非空且格式合法",
              bool(ENDPOINT_RE.match(local_mapped)), f"mapped={local_mapped!r}")
        rows = (card or {}).get("rows", [])
        xor_rows = [row for row in rows if row and row[0] == "XOR-MAPPED-ADDRESS"]
        check("STUN 结果表含 XOR-MAPPED-ADDRESS 行",
              bool(xor_rows) and bool(xor_rows[0][1]),
              f"rows={rows[:3]}")
        check("STUN 模拟 NAT 映射与内网地址不同",
              stun_metrics.get("模拟公网映射", "") not in ("", local_mapped),
              f"nat={stun_metrics.get('模拟公网映射')} local={local_mapped}")
        attr_row = [row for row in rows if row and row[0] == "响应属性数量"]
        check("STUN 响应属性数量 >= 4",
              bool(attr_row) and int(attr_row[0][1]) >= 4,
              f"attr_row={attr_row}")
        check("STUN 服务器请求/响应计数 > 0",
              int(stun_metrics.get("STUN 请求数", "0") or 0) > 0
              and int(stun_metrics.get("STUN 响应数", "0") or 0) > 0,
              f"metrics={stun_metrics}")

        # ---- 4. ICE 候选卡 -------------------------------------------------
        card = run_card(base, "candidates")
        candidate_metrics = metrics(card)
        check("候选卡运行完成", bool(card) and card.get("status") == "done",
              f"status={(card or {}).get('status')} error={(card or {}).get('error')}")
        counts_text = candidate_metrics.get("host / srflx / relay", "")
        counts = [int(part.strip()) for part in counts_text.split("/") if part.strip().isdigit()]
        check("候选 3 类数量均 > 0（host/srflx/relay）",
              len(counts) == 3 and all(count > 0 for count in counts),
              f"counts={counts_text!r}")
        candidate_rows = (card or {}).get("rows", [])
        types = {row[0] for row in candidate_rows if row}
        check("候选表包含 host / srflx / relay 三种类型",
              {"host", "srflx", "relay"}.issubset(types), f"types={sorted(types)}")
        priorities = []
        for row in candidate_rows:
            if len(row) >= 2 and row[0] in ("host", "srflx", "relay"):
                try:
                    priorities.append(int(row[1]))
                except ValueError:
                    pass
        check("候选按优先级降序排列",
              bool(priorities) and priorities == sorted(priorities, reverse=True),
              f"priorities={priorities}")
        check("候选信令文本往返一致",
              candidate_metrics.get("往返解析") == "一致",
              f"roundtrip={candidate_metrics.get('往返解析')}")

        # ---- 5. P2P 打洞卡 -------------------------------------------------
        card = run_card(base, "punch")
        punch_metrics = metrics(card)
        check("打洞卡运行完成", bool(card) and card.get("status") == "done",
              f"status={(card or {}).get('status')} error={(card or {}).get('error')}")
        check("打洞成功（直连场景）", punch_metrics.get("直连打洞") == "成功",
              f"metrics={punch_metrics}")
        punch_rows = (card or {}).get("rows", [])
        direct_rows = [row for row in punch_rows if row and row[0] == "直连"]
        check("打洞结果表含 A/B 两行且成功检查 > 0",
              len(direct_rows) == 2 and all(
                  int(row[4].split("/")[-1].strip() or 0) > 0 for row in direct_rows),
              f"direct_rows={direct_rows}")
        check("弱网场景打洞也成功", punch_metrics.get("弱网打洞") == "成功",
              f"lossy={punch_metrics.get('弱网打洞')}")
        check("弱网统计有真实转发包",
              int(punch_metrics.get("检查总数", "0") or 0) > 0,
              f"metrics={punch_metrics}")
        direct_pairs = [
            (row[2], row[3]) for row in direct_rows if len(row) >= 4
        ]
        check("打洞两侧本地/远端候选互不相同（防自环回归）",
              len(direct_pairs) == 2 and all(local != remote for local, remote in direct_pairs)
              and direct_pairs[0][0] == direct_pairs[1][1]
              and direct_pairs[0][1] == direct_pairs[1][0],
              f"pairs={direct_pairs}")
        punch_logs = "\n".join((card or {}).get("logs", []))
        check("打洞日志逐步骤记录 Binding Request / Response",
              "Binding Request tx=" in punch_logs and "Binding Response tx=" in punch_logs
              and "USE-CANDIDATE" in punch_logs,
              "日志缺少逐包步骤")
        check("打洞日志含候选交换（A/B 各一行）",
              "A 收到对端候选" in punch_logs and "B 收到对端候选" in punch_logs,
              "缺少候选交换日志")

        # ---- 6. TURN 卡 ----------------------------------------------------
        card = run_card(base, "turn")
        turn_metrics = metrics(card)
        check("TURN 卡运行完成", bool(card) and card.get("status") == "done",
              f"status={(card or {}).get('status')} error={(card or {}).get('error')}")
        check("TURN A/B 中继端点均合法",
              bool(ENDPOINT_RE.match(turn_metrics.get("A 中继端点", "")))
              and bool(ENDPOINT_RE.match(turn_metrics.get("B 中继端点", ""))),
              f"metrics={turn_metrics}")
        turn_rows = (card or {}).get("rows", [])
        relay_ok = [row for row in turn_rows if row and ("A → B" in row[0] or "B → A" in row[0])]
        check("TURN 双向 Send/Data 均成功",
              len(relay_ok) == 2 and all(len(row) > 2 and row[2] == "成功" for row in relay_ok),
              f"rows={relay_ok}")
        turn_logs = "\n".join((card or {}).get("logs", []))
        check("TURN 中继流量可复算（A→B / B→A 各 30 B，共 60 B）",
              "60 字节" in (card or {}).get("summary", "")
              and all(any("30 B" in cell for cell in row) for row in relay_ok),
              f"summary={(card or {}).get('summary')} rows={relay_ok}")
        check("TURN 日志记录 Allocate / Send(Data) / stats",
              "Allocation" in turn_logs and "经中继" in turn_logs
              and "alloc=2" in turn_logs and "c2p=2" in turn_logs
              and "p2c=2" in turn_logs,
              "TURN 日志缺少阶段")

        # ---- 7. NAT 卡 -----------------------------------------------------
        card = run_card(base, "nat")
        nat_metrics = metrics(card)
        check("NAT 卡运行完成", bool(card) and card.get("status") == "done",
              f"status={(card or {}).get('status')} error={(card or {}).get('error')}")
        check("四类 NAT 分类 4/4 一致", nat_metrics.get("分类一致") == "4 / 4",
              f"match={nat_metrics.get('分类一致')}")
        cone_text = nat_metrics.get("锥形直连成功", "0 / 9")
        cone_success = int(cone_text.split("/")[0].strip()) if "/" in cone_text else 0
        sym_text = nat_metrics.get("对称型直连成功", "9 / 3")
        sym_success = int(sym_text.split("/")[0].strip()) if "/" in sym_text else 9
        check("锥形 NAT 直连成功率 > 0", cone_success > 0, f"cone={cone_text}")
        check("Symmetric NAT 直连成功率为 0（需 TURN 兜底）",
              sym_success == 0, f"symmetric={sym_text}")
        nat_rows = (card or {}).get("rows", [])
        nat_logs = "\n".join((card or {}).get("logs", []))
        check("NAT 探测日志覆盖 FullCone/Restricted/PortRestricted/Symmetric",
              all(name in nat_logs for name in
                  ("FullCone", "Restricted", "PortRestricted", "Symmetric")),
              "NAT 日志缺少类型")
        check("NAT 表包含四类行为",
              len(nat_rows) == 4 and all("FullCone" in row[0] or "Symmetric" in row[0]
                                         or "Restricted" in row[0] for row in nat_rows),
              f"rows={nat_rows}")

        # ---- 8. 本机网络信息卡 --------------------------------------------
        card = run_card(base, "netinfo")
        netinfo_metrics = metrics(card)
        check("网络信息卡运行完成", bool(card) and card.get("status") == "done",
              f"status={(card or {}).get('status')} error={(card or {}).get('error')}")
        netinfo_rows = (card or {}).get("rows", [])
        interface_names = {row[0] for row in netinfo_rows if row}
        check("网络接口表包含 lo 与 eth0",
              "lo" in interface_names and "eth0" in interface_names,
              f"interfaces={sorted(interface_names)}")
        check("P2P host 候选数量 > 0",
              int(netinfo_metrics.get("P2P host 候选", "0 个").split()[0] or 0) > 0,
              f"metrics={netinfo_metrics}")

        # ---- 9. 生产 TCP 端口只读探测 -------------------------------------
        if args.skip_probe:
            print("[INFO] --skip-probe：跳过生产端口探测")
        else:
            status, probe = get_json(base + "/api/public_probe", timeout=8.0)
            check("公网只读探测返回 200 + JSON",
                  status == 200 and bool(probe), f"status={status} body={probe}")
            check("探测目标为 8.148.80.173:30003",
                  bool(probe) and probe.get("target") == "8.148.80.173:30003",
                  f"target={(probe or {}).get('target')}")
            check("只读探测发送 0 字节",
                  bool(probe) and int(probe.get("bytes_sent", 1)) == 0,
                  f"bytes_sent={(probe or {}).get('bytes_sent')}")
            check("只读探测记录 connect 耗时",
                  bool(probe) and float(probe.get("connect_ms", 0)) > 0,
                  f"connect_ms={(probe or {}).get('connect_ms')}")
            check("生产 TCP ICE 端口连通",
                  bool(probe) and bool(probe.get("connected")),
                  f"error={(probe or {}).get('error')}")

        # ---- 10. 一键全跑 --------------------------------------------------
        status, _ = http_get(base + "/api/reset")
        status, body = get_json(base + "/api/run_all", timeout=5.0)
        check("一键全跑入队成功", status == 200 and bool(body and body.get("ok")),
              f"status={status} body={body}")
        state = wait_state(
            base,
            lambda s: (s.get("summary", {}).get("done", 0) >= 6
                       and not s.get("busy") and not s.get("queue")),
            timeout=45.0,
        )
        summary = (state or {}).get("summary", {})
        check("一键全跑 6 张全部完成",
              summary.get("done") == 6 and summary.get("errors") == 0,
              f"summary={summary}")
        check("一键全跑后无失败卡片",
              bool(state) and all(c.get("status") == "done" for c in state.get("cards", [])),
              f"statuses={[c.get('status') for c in (state or {}).get('cards', [])]}")
        check("状态 JSON 记录一键全跑次数与时刻（供汇总表）",
              bool(state) and int(state.get("run_all_count", 0)) >= 1
              and bool(state.get("run_all_at")),
              f"count={(state or {}).get('run_all_count')} at={(state or {}).get('run_all_at')}")
        durations = [int(c.get("duration_ms", -1)) for c in (state or {}).get("cards", [])]
        check("一键全跑每张卡都有耗时字段（>= 0 ms，且多数 > 0）",
              bool(state) and len(durations) == 6 and all(value >= 0 for value in durations)
              and sum(1 for value in durations if value > 0) >= 4,
              f"durations={durations}")
        status, page_after = http_get(base + "/", timeout=5.0)
        page_after_text = page_after.decode("utf-8", "replace")
        check("一键全跑后页面包含汇总表容器",
              status == 200 and "runsum" in page_after_text
              and "合计（串行执行）" in page_after_text,
              f"status={status}")

        # ---- 11. 收尾：状态仍可读 -----------------------------------------
        status, final_state = get_json(base + "/api/state", timeout=5.0)
        check("收尾时 /api/state 仍返回 200",
              status == 200 and bool(final_state and final_state.get("ok")),
              f"status={status}")

    finally:
        if started is not None and not args.keep:
            started.send_signal(signal.SIGTERM)
            try:
                started.wait(timeout=15)
            except subprocess.TimeoutExpired:
                started.kill()
            print("[INFO] 已停止自动拉起的服务")
        elif started is not None and args.keep:
            print(f"[INFO] --keep：服务仍在运行 pid={started.pid}")
        if log_file is not None:
            log_file.close()

    print(f"checks={checks} failures={failures}")
    if failures:
        print("失败明细：", file=sys.stderr)
        for line in fail_lines:
            print("  - " + line, file=sys.stderr)
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
