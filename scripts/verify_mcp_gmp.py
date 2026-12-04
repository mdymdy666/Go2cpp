#!/usr/bin/env python3
"""MCP GMP 监控链路验收（真实数据，不 mock）。

覆盖：
  * 无 key / 空 key 启动 server → 退出码 2 + stderr 说明原因；
  * 错误 key / 缺 apiKey → initialize 返回 -32001；未授权 tools/list、tools/call 一律 -32001；
  * 正确 key → initialize serverInfo（go2cpp-gmp-monitor / 1.0 / 2025-06-18）；
  * tools/list → 恰好 2 个工具，gmp_status endpoint 枚举 5 个；
  * gmp_status 5 个端点全部真的 GET 30201，关键字段真实存在；
  * 8 KiB 截断标记与实际 body 大小一致；
  * run_command 真的执行 curl / ls，stdout 与直连 30201 的 pid 一致；
  * run_command 白名单外命令被拒（-32602）；
  * server 的请求/响应日志确实写到 stderr。

用法：python3 scripts/verify_mcp_gmp.py
输出末行：`checks=N failures=0`；退出码 0=全过，1=有失败，3=前置服务不可达。
"""

from __future__ import annotations

import json
import os
import re
import select
import subprocess
import sys
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SERVER = Path(__file__).resolve().with_name("mcp_gmp_server.py")
DEBUG_BASE = "http://127.0.0.1:30201"
# 仅测试用 key：通过环境变量传给 server，代码里不保存任何真实凭据。
TEST_API_KEY = "h63-verify-key-20261204"

checks = 0
failures = 0


def check(name: str, ok: bool, detail: str = "") -> None:
    global checks, failures
    checks += 1
    line = ("PASS " if ok else "FAIL ") + name
    if detail:
        line += " " + detail
    print(line)
    if not ok:
        failures += 1


def http_get_json(path: str, timeout: float = 10.0):
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open(DEBUG_BASE + path, timeout=timeout) as response:
        return json.loads(response.read().decode("utf-8"))


class Session:
    """一条 stdio 会话；stderr 用 PIPE 收集，便于断言 [mcp] 日志。"""

    def __init__(self, api_key: str) -> None:
        self.proc = subprocess.Popen(
            [sys.executable, str(SERVER), "--api-key", api_key],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            bufsize=1,
        )
        self.next_id = 1
        self.stderr_text = ""

    def request(self, method: str, params: dict | None = None, timeout: float = 20.0) -> dict:
        assert self.proc.stdin is not None and self.proc.stdout is not None
        req_id = self.next_id
        self.next_id += 1
        payload = {"jsonrpc": "2.0", "id": req_id, "method": method}
        if params is not None:
            payload["params"] = params
        self.proc.stdin.write(json.dumps(payload, ensure_ascii=False) + "\n")
        self.proc.stdin.flush()

        ready, _, _ = select.select([self.proc.stdout.fileno()], [], [], timeout)
        if not ready:
            raise RuntimeError(f"timeout waiting for {method}")
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError(f"server exited before {method} response (rc={self.proc.poll()})")
        message = json.loads(line)
        if message.get("id") != req_id:
            raise RuntimeError(f"response id mismatch for {method}: {message.get('id')!r}")
        return message

    def close(self, timeout: float = 5.0) -> None:
        if self.proc.poll() is None:
            try:
                if self.proc.stdin is not None:
                    self.proc.stdin.close()
            except OSError:
                pass
            try:
                self.proc.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                self.proc.wait(timeout=timeout)
        if self.proc.stderr is not None:
            try:
                self.stderr_text = self.proc.stderr.read()
            except ValueError:
                self.stderr_text = ""


def initialize_params(api_key: str | None) -> dict:
    params = {
        "protocolVersion": "2025-06-18",
        "capabilities": {},
        "clientInfo": {"name": "h63-verify", "version": "1.0"},
    }
    if api_key is not None:
        params["apiKey"] = api_key
    return params


def tool_text(result: dict) -> str:
    content = result.get("content") or []
    if content and isinstance(content[0], dict) and content[0].get("type") == "text":
        return content[0].get("text") or ""
    return ""


def call_tool(session: Session, name: str, arguments: dict) -> dict:
    response = session.request("tools/call", {"name": name, "arguments": arguments})
    return response


def main() -> int:
    if not SERVER.is_file():
        print(f"FAIL server script missing: {SERVER}")
        return 3
    try:
        live_resources = http_get_json("/debug/resources")
        live_scheduler = http_get_json("/debug/scheduler")
    except Exception as exc:
        print(f"SKIP debug service unreachable at {DEBUG_BASE}: {exc!r}")
        print("     start it with: GO2CPP_DEBUG_HTTP_PORT=30201 ./.build-gmp/gmp_demo")
        return 3

    check("prereq_debug_service", True, f"pid={live_resources.get('pid')}")
    check(
        "prereq_scheduler",
        live_scheduler.get("scheduler", {}).get("processor_count", 0) > 0,
        f"processor_count={live_scheduler.get('scheduler', {}).get('processor_count')}",
    )

    # ---------- 1. 无 key / 空 key ----------
    clean_env = {k: v for k, v in os.environ.items() if k != "MCP_API_KEY"}
    no_key = subprocess.run(
        [sys.executable, str(SERVER)],
        capture_output=True,
        text=True,
        env=clean_env,
        timeout=20,
    )
    check("server_no_key_exit2", no_key.returncode == 2, f"rc={no_key.returncode}")
    check(
        "server_no_key_reason",
        "MCP_API_KEY" in no_key.stderr and "refusing to start" in no_key.stderr,
        f"stderr={no_key.stderr.strip().splitlines()[:1]}",
    )

    empty_env = dict(clean_env)
    empty_env["MCP_API_KEY"] = ""
    empty_key = subprocess.run(
        [sys.executable, str(SERVER)],
        capture_output=True,
        text=True,
        env=empty_env,
        timeout=20,
    )
    check("server_empty_key_exit2", empty_key.returncode == 2, f"rc={empty_key.returncode}")

    # ---------- 2. 错误 key：initialize / tools 全被拒 ----------
    bad = Session(TEST_API_KEY)
    wrong = bad.request("initialize", initialize_params(TEST_API_KEY + "-wrong"))
    wrong_error = wrong.get("error") or {}
    check(
        "wrong_key_initialize_-32001",
        wrong_error.get("code") == -32001,
        f"code={wrong_error.get('code')} message={wrong_error.get('message')}",
    )
    missing = bad.request("initialize", initialize_params(None))
    missing_error = missing.get("error") or {}
    check(
        "missing_key_initialize_-32001",
        missing_error.get("code") == -32001,
        f"code={missing_error.get('code')} message={missing_error.get('message')}",
    )
    unauth_list = bad.request("tools/list", {})
    check(
        "unauthorized_tools_list_-32001",
        (unauth_list.get("error") or {}).get("code") == -32001,
        f"code={(unauth_list.get('error') or {}).get('code')}",
    )
    unauth_call = bad.request(
        "tools/call", {"name": "gmp_status", "arguments": {"endpoint": "/debug/scheduler"}}
    )
    check(
        "unauthorized_tools_call_-32001",
        (unauth_call.get("error") or {}).get("code") == -32001,
        f"code={(unauth_call.get('error') or {}).get('code')}",
    )
    bad.close()

    # ---------- 3. 正确 key ----------
    session = Session(TEST_API_KEY)
    init = session.request("initialize", initialize_params(TEST_API_KEY))
    check("initialize_ok", "error" not in init, "" if "error" not in init else str(init["error"]))
    info = (init.get("result") or {}).get("serverInfo") or {}
    check("server_info_name", info.get("name") == "go2cpp-gmp-monitor", f"name={info.get('name')}")
    check("server_info_version", info.get("version") == "1.0", f"version={info.get('version')}")
    check(
        "protocol_version",
        (init.get("result") or {}).get("protocolVersion") == "2025-06-18",
        f"protocolVersion={(init.get('result') or {}).get('protocolVersion')}",
    )

    tools_response = session.request("tools/list", {})
    tools = (tools_response.get("result") or {}).get("tools") or []
    names = [tool.get("name") for tool in tools]
    check("tools_list_count2", len(tools) == 2, f"count={len(tools)}")
    check("tools_list_names", names == ["gmp_status", "run_command"], f"names={names}")
    schema = next((t.get("inputSchema") for t in tools if t.get("name") == "gmp_status"), {})
    enum = ((schema.get("properties") or {}).get("endpoint") or {}).get("enum") or []
    check(
        "gmp_status_endpoint_enum5",
        len(enum) == 5 and set(enum) == set(
            ["/debug/scheduler", "/debug/events", "/debug/sync", "/debug/resources", "/debug/fibers"]
        ),
        f"enum={enum}",
    )

    # ---------- 4. 5 个端点（真实 GET + 截断一致性） ----------
    observed: dict[str, dict] = {}

    def fetch(endpoint: str):
        response = call_tool(session, "gmp_status", {"endpoint": endpoint})
        if "error" in response:
            return None, None
        return response["result"], observed.setdefault(
            endpoint, response["result"].get("structuredContent") or {}
        )

    scheduler_result, scheduler_meta = fetch("/debug/scheduler")
    if scheduler_result is None:
        check("scheduler_call_ok", False, "tools/call error")
    else:
        check("scheduler_call_ok", True, f"http={scheduler_meta.get('http_status')}")
        scheduler_json = scheduler_meta.get("json") or {}
        scheduler = scheduler_json.get("scheduler") or {}
        check(
            "scheduler_real_json",
            scheduler_meta.get("http_status") == 200
            and isinstance(scheduler.get("processor_count"), int)
            and scheduler.get("processor_count") > 0
            and scheduler.get("worker_count", 0) > 0,
            "processor_count=%s worker_count=%s"
            % (scheduler.get("processor_count"), scheduler.get("worker_count")),
        )
        check(
            "scheduler_runqueue",
            isinstance(scheduler.get("runnable_total"), int)
            and isinstance(scheduler.get("runqueue"), dict),
            "runnable_total=%s runqueue=%s"
            % (scheduler.get("runnable_total"), json.dumps(scheduler.get("runqueue"))),
        )
        text = tool_text(scheduler_result)
        check(
            "scheduler_text_is_raw_json",
            text.lstrip().startswith("{") and "processor_count" in text,
            f"bytes={len(text)}",
        )

    events_result, events_meta = fetch("/debug/events")
    if events_result is None:
        check("events_call_ok", False, "tools/call error")
    else:
        events_text = tool_text(events_result)
        totals = {}
        for field in ("park_total", "wake_total", "steal_ok_total"):
            found = re.search(rf'"{field}"\s*:\s*(\d+)', events_text)
            if found:
                totals[field] = int(found.group(1))
        check(
            "events_call_ok",
            events_meta.get("http_status") == 200 and len(totals) == 3,
            f"http={events_meta.get('http_status')} "
            f"park_total={totals.get('park_total')} wake_total={totals.get('wake_total')} "
            f"steal_ok_total={totals.get('steal_ok_total')}",
        )
        check(
            "events_truncated_consistent",
            events_meta.get("truncated") == (events_meta.get("bytes", 0) > 8192),
            f"bytes={events_meta.get('bytes')} truncated={events_meta.get('truncated')}",
        )

    sync_result, sync_meta = fetch("/debug/sync")
    if sync_result is None:
        check("sync_call_ok", False, "tools/call error")
    else:
        sync_json = sync_meta.get("json") or {}
        check(
            "sync_call_ok",
            sync_meta.get("http_status") == 200
            and isinstance(sync_json.get("total_waiters"), int)
            and isinstance(sync_json.get("components"), dict),
            f"total_waiters={sync_json.get('total_waiters')}",
        )

    resources_result, resources_meta = fetch("/debug/resources")
    if resources_result is None:
        check("resources_call_ok", False, "tools/call error")
    else:
        resources_json = resources_meta.get("json") or {}
        process = resources_json.get("process") or {}
        check(
            "resources_call_ok",
            resources_meta.get("http_status") == 200
            and process.get("threads", 0) > 0
            and process.get("vm_rss_kb", 0) > 0,
            "threads=%s vm_rss_kb=%s" % (process.get("threads"), process.get("vm_rss_kb")),
        )
        check(
            "resources_pid_matches_live",
            process.get("pid") == live_resources.get("pid")
            or resources_json.get("pid") == live_resources.get("pid"),
            f"mcp_pid={resources_json.get('pid')} live_pid={live_resources.get('pid')}",
        )

    fibers_result, fibers_meta = fetch("/debug/fibers")
    if fibers_result is None:
        check("fibers_call_ok", False, "tools/call error")
    else:
        fibers_json = fibers_meta.get("json") or {}
        check(
            "fibers_call_ok",
            fibers_meta.get("http_status") == 200
            and isinstance(fibers_json.get("fibers"), list)
            and fibers_json.get("fiber_count", 0) >= 1,
            "fiber_count=%s registry_count=%s"
            % (fibers_json.get("fiber_count"), fibers_json.get("registry_count")),
        )

    # 截断标记对全部端点自洽
    for endpoint in (
        "/debug/scheduler",
        "/debug/events",
        "/debug/sync",
        "/debug/resources",
        "/debug/fibers",
    ):
        meta = observed.get(endpoint) or {}
        check(
            f"truncated_consistent[{endpoint}]",
            meta.get("truncated") == (meta.get("bytes", 0) > 8192),
            f"bytes={meta.get('bytes')} truncated={meta.get('truncated')}",
        )

    # ---------- 5. run_command 真实执行 ----------
    curl_result = call_tool(
        session,
        "run_command",
        {"command": "curl -s http://127.0.0.1:30201/debug/resources"},
    )
    if "error" in curl_result:
        check("run_command_curl_exec", False, str(curl_result["error"]))
    else:
        payload = curl_result["result"].get("structuredContent") or {}
        stdout = payload.get("stdout") or ""
        parsed_ok = False
        parsed = {}
        try:
            parsed = json.loads(stdout)
            parsed_ok = parsed.get("process", {}).get("vm_rss_kb", 0) > 0
        except json.JSONDecodeError:
            parsed_ok = False
        check(
            "run_command_curl_exec",
            payload.get("exit_code") == 0 and parsed_ok,
            "exit_code=%s stdout_bytes=%d"
            % (payload.get("exit_code"), len(stdout)),
        )
        check(
            "run_command_stdout_real_service",
            parsed.get("pid") == live_resources.get("pid"),
            "stdout pid=%s live pid=%s"
            % (parsed.get("pid"), live_resources.get("pid")),
        )

    ls_result = call_tool(
        session,
        "run_command",
        {"command": f"ls {ROOT / 'docs/demos'}"},
    )
    if "error" in ls_result:
        check("run_command_ls_exec", False, str(ls_result["error"]))
    else:
        payload = ls_result["result"].get("structuredContent") or {}
        check(
            "run_command_ls_exec",
            payload.get("exit_code") == 0
            and "manual-demo-script.md" in (payload.get("stdout") or ""),
            "exit_code=%s" % payload.get("exit_code"),
        )

    blocked = call_tool(
        session,
        "run_command",
        {"command": "rm -rf /tmp/h63-mcp-should-not-exist"},
    )
    check(
        "run_command_allowlist_reject",
        (blocked.get("error") or {}).get("code") == -32602,
        f"code={(blocked.get('error') or {}).get('code')}",
    )
    check(
        "run_command_reject_no_side_effect",
        not Path("/tmp/h63-mcp-should-not-exist").exists(),
        "path absent",
    )

    # ---------- 6. server 日志写 stderr ----------
    session.close()
    check(
        "server_logs_stderr",
        "[mcp] recv" in session.stderr_text and "initialize accepted" in session.stderr_text,
        "stderr_lines=%d" % len(session.stderr_text.splitlines()),
    )
    check(
        "server_hides_key",
        TEST_API_KEY not in session.stderr_text,
        "api key not present in logs",
    )

    print(f"checks={checks} failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
