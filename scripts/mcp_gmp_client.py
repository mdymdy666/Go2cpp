#!/usr/bin/env python3
"""agent 侧 MCP 客户端（stdio 子进程模拟一次 agent 会话）。

它按 `MCP_API_KEY` 启动 `mcp_gmp_server.py`，依次演示：
  1. initialize（带 apiKey）→ 打印 serverInfo
  2. tools/list           → 打印两个工具名
  3. tools/call gmp_status(/debug/scheduler) → processor_count/worker_count/runnable_total/runqueue
  4. tools/call gmp_status(/debug/events)    → park_total/wake_total/steal_ok_total
  5. tools/call run_command(curl .../debug/resources) → stdout 前 3 行
  6. 负例：用错误 apiKey 再 initialize → 断言 error -32001

用法：
  export MCP_API_KEY='demo-key-...'
  python3 scripts/mcp_gmp_client.py
退出码：0 = 全部断言通过；1 = 有断言失败；2 = 未配置密钥/前置不满足。
"""

from __future__ import annotations

import argparse
import json
import os
import re
import select
import subprocess
import sys
from pathlib import Path

SERVER = Path(__file__).resolve().with_name("mcp_gmp_server.py")
CLIENT_NAME = "go2cpp-mcp-client"
CLIENT_VERSION = "0.1"


def log(message: str) -> None:
    print(f"[mcp-client] {message}", flush=True)


class McpSession:
    """一条 stdio 会话 = 一个 server 子进程。"""

    def __init__(self, api_key: str, server: Path = SERVER) -> None:
        self.proc = subprocess.Popen(
            [sys.executable, str(server), "--api-key", api_key],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=None,  # 继承：server 的 [mcp] 日志直接出现在终端，便于录制
            text=True,
            encoding="utf-8",
            bufsize=1,
        )
        self.next_id = 1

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
            raise RuntimeError(f"timeout waiting for {method} response after {timeout}s")
        line = self.proc.stdout.readline()
        if not line:
            raise RuntimeError(
                f"server exited before responding to {method} (returncode={self.proc.poll()})"
            )
        message = json.loads(line)
        if message.get("id") != req_id:
            raise RuntimeError(f"unexpected response id {message.get('id')!r} for {method}")
        return message

    def notify(self, method: str, params: dict | None = None) -> None:
        assert self.proc.stdin is not None
        payload = {"jsonrpc": "2.0", "method": method}
        if params is not None:
            payload["params"] = params
        self.proc.stdin.write(json.dumps(payload, ensure_ascii=False) + "\n")
        self.proc.stdin.flush()

    def close(self, timeout: float = 5.0) -> None:
        if self.proc.poll() is not None:
            return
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


def tool_text(result: dict) -> str:
    content = result.get("content") or []
    if content and isinstance(content[0], dict) and content[0].get("type") == "text":
        return content[0].get("text") or ""
    return ""


def tool_json(result: dict) -> tuple[dict | None, dict]:
    structured = result.get("structuredContent")
    if isinstance(structured, dict) and isinstance(structured.get("json"), (dict, list)):
        return structured["json"], structured
    try:
        return json.loads(tool_text(result)), structured if isinstance(structured, dict) else {}
    except json.JSONDecodeError:
        return None, structured if isinstance(structured, dict) else {}


def call_tool(session: McpSession, name: str, arguments: dict) -> dict:
    response = session.request("tools/call", {"name": name, "arguments": arguments})
    if "error" in response:
        raise RuntimeError(f"tools/call {name} failed: {response['error']}")
    return response["result"]


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="Go2Cpp GMP MCP client (stdio)")
    parser.add_argument("--api-key", default=None, help="API key（默认读 MCP_API_KEY）")
    args = parser.parse_args(argv)

    api_key = (args.api_key or os.environ.get("MCP_API_KEY", "")).strip()
    if not api_key:
        log("ERROR: MCP_API_KEY is not configured (set env MCP_API_KEY=... or pass --api-key)")
        return 2
    if not SERVER.is_file():
        log(f"ERROR: server script not found: {SERVER}")
        return 2

    failures = 0

    def check(ok: bool, name: str, detail: str = "") -> None:
        nonlocal failures
        if ok:
            log(f"PASS {name}" + (f" {detail}" if detail else ""))
        else:
            failures += 1
            log(f"FAIL {name}" + (f" {detail}" if detail else ""))

    log(f"connecting via stdio: {SERVER} (api key sha256 前缀不打印)")
    session = McpSession(api_key)
    try:
        # 1) initialize：必须带 apiKey
        init = session.request(
            "initialize",
            {
                "protocolVersion": "2025-06-18",
                "capabilities": {},
                "clientInfo": {"name": CLIENT_NAME, "version": CLIENT_VERSION},
                "apiKey": api_key,
            },
        )
        check("error" not in init, "initialize authorized")
        if "error" in init:
            log(f"initialize error: {init['error']}")
            return 1
        info = init["result"]["serverInfo"]
        log(
            "serverInfo name=%s version=%s protocolVersion=%s"
            % (info.get("name"), info.get("version"), init["result"].get("protocolVersion"))
        )
        check(info.get("name") == "go2cpp-gmp-monitor", "serverInfo.name == go2cpp-gmp-monitor")
        check(info.get("version") == "1.0", "serverInfo.version == 1.0")
        session.notify("notifications/initialized")

        # 2) tools/list
        tools_response = session.request("tools/list", {})
        check("error" not in tools_response, "tools/list authorized")
        tools = tools_response.get("result", {}).get("tools", [])
        names = [tool.get("name") for tool in tools]
        log(f"tools: {', '.join(str(n) for n in names)}")
        check(names == ["gmp_status", "run_command"], "tools/list has exactly 2 tools")

        # 3) gmp_status scheduler
        scheduler_result = call_tool(session, "gmp_status", {"endpoint": "/debug/scheduler"})
        scheduler_data, scheduler_meta = tool_json(scheduler_result)
        check(isinstance(scheduler_data, dict), "gmp_status scheduler returned JSON")
        check(scheduler_meta.get("http_status") == 200, "gmp_status scheduler http_status == 200")
        scheduler = scheduler_data.get("scheduler") if isinstance(scheduler_data, dict) else None
        check(isinstance(scheduler, dict), "scheduler payload has scheduler object")
        if isinstance(scheduler, dict):
            processor_count = scheduler.get("processor_count")
            worker_count = scheduler.get("worker_count")
            runnable_total = scheduler.get("runnable_total")
            runqueue = scheduler.get("runqueue")
            log(
                "gmp_status /debug/scheduler -> processor_count=%s worker_count=%s "
                "runnable_total=%s runqueue=%s"
                % (
                    processor_count,
                    worker_count,
                    runnable_total,
                    json.dumps(runqueue, ensure_ascii=False),
                )
            )
            check(isinstance(processor_count, int) and processor_count > 0, "processor_count > 0")
            check(isinstance(runnable_total, int) and runnable_total >= 0, "runnable_total >= 0")
            check(isinstance(runqueue, dict), "runqueue is an object")

        # 4) gmp_status events（26 KB 左右，会被 8 KiB 截断，所以从文本提取计数）
        events_result = call_tool(session, "gmp_status", {"endpoint": "/debug/events"})
        events_text = tool_text(events_result)
        events_meta = events_result.get("structuredContent") or {}
        totals: dict[str, int] = {}
        for field in ("park_total", "wake_total", "steal_ok_total"):
            found = re.search(rf'"{field}"\s*:\s*(\d+)', events_text)
            if found:
                totals[field] = int(found.group(1))
        log(
            "gmp_status /debug/events -> park_total=%s wake_total=%s steal_ok_total=%s "
            "(bytes=%s truncated=%s)"
            % (
                totals.get("park_total"),
                totals.get("wake_total"),
                totals.get("steal_ok_total"),
                events_meta.get("bytes"),
                events_meta.get("truncated"),
            )
        )
        check(len(totals) == 3, "events has park_total/wake_total/steal_ok_total")
        check(bool(events_meta.get("truncated")), "events body marked truncated (>8 KiB)")

        # 5) run_command：真实执行 curl
        command = "curl -s http://127.0.0.1:30201/debug/resources"
        command_result = call_tool(session, "run_command", {"command": command})
        command_payload = command_result.get("structuredContent") or {}
        log(
            "run_command -> %r exit_code=%s timed_out=%s"
            % (command, command_payload.get("exit_code"), command_payload.get("timed_out"))
        )
        check(command_payload.get("exit_code") == 0, "run_command exit_code == 0")
        stdout = command_payload.get("stdout") or ""
        check(bool(stdout.strip()), "run_command stdout is non-empty")
        check("vm_rss_kb" in stdout, "run_command stdout contains real /debug/resources JSON")
        log("run_command stdout (first 3 lines):")
        for line in stdout.splitlines()[:3]:
            print(f"    {line[:240]}")

        # 6) 负例：错误 apiKey 必须被拒绝
        log("negative check: initialize with a wrong apiKey (separate server process)")
        wrong_session = McpSession(api_key)
        try:
            rejected = wrong_session.request(
                "initialize",
                {
                    "protocolVersion": "2025-06-18",
                    "capabilities": {},
                    "clientInfo": {"name": CLIENT_NAME, "version": CLIENT_VERSION},
                    "apiKey": api_key + "-wrong",
                },
            )
            error = rejected.get("error") or {}
            log(
                "negative initialize -> error code=%s message=%s"
                % (error.get("code"), error.get("message"))
            )
            check(error.get("code") == -32001, "wrong apiKey rejected with -32001")
        finally:
            wrong_session.close()
    except Exception as exc:
        failures += 1
        log(f"FAIL unexpected exception: {exc!r}")
    finally:
        session.close()

    log(f"done: failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        sys.exit(130)
