#!/usr/bin/env python3
"""Go2Cpp GMP 只读监控 MCP server（stdio 传输）。

协议：JSON-RPC 2.0，一行一条消息；MCP protocolVersion `2025-06-18`。

认证：
  * 启动时从 `MCP_API_KEY` 环境变量或 `--api-key` 读密钥；两者都没有/为空
    **拒绝启动**（stderr 打印原因，退出码 2）。
  * `initialize` 必须带 `params.apiKey`（兼容 `params.meta.apiKey` 与
    `params._meta.apiKey`）；不匹配返回 JSON-RPC error `-32001 unauthorized`。
  * 未授权会话的 `tools/list` / `tools/call` 一律拒绝（除非请求自带正确 apiKey）。

工具（全部真实执行，不 mock）：
  * `gmp_status`  GET `http://127.0.0.1:30201` 的 5 个只读 debug 端点，
    正文原样返回；超过 8 KiB 截断并标记 `truncated=true`。
  * `run_command` 只允许白名单前缀，`subprocess.run(shell=True, timeout=15)`，
    返回 `stdout` / `stderr` / `exit_code`。

用法：
  export MCP_API_KEY='demo-key-...'
  python3 scripts/mcp_gmp_server.py
"""

from __future__ import annotations

import argparse
import hashlib
import hmac
import json
import os
import subprocess
import sys
import time
import urllib.request

PROTOCOL_VERSION = "2025-06-18"
SERVER_NAME = "go2cpp-gmp-monitor"
SERVER_VERSION = "1.0"
DEFAULT_DEBUG_BASE = "http://127.0.0.1:30201"
ALLOWED_ENDPOINTS = (
    "/debug/scheduler",
    "/debug/events",
    "/debug/sync",
    "/debug/resources",
    "/debug/fibers",
)
MAX_BODY_BYTES = 8192
RUN_TIMEOUT_SECONDS = 15
MAX_CAPTURE_CHARS = 32768
ALLOWED_PREFIXES = (
    "curl ",
    "cmake --build ",
    "ls ",
    "cat ",
    "ss ",
    "pgrep ",
    "wc ",
    "head ",
    "tail ",
)

DEBUG_BASE = DEFAULT_DEBUG_BASE


def log(message: str) -> None:
    print(f"[mcp] {message}", file=sys.stderr, flush=True)


class ToolError(Exception):
    """工具层错误，带 JSON-RPC 错误码。"""

    def __init__(self, code: int, message: str) -> None:
        super().__init__(message)
        self.code = code
        self.message = message


def error(req_id, code: int, message: str) -> dict:
    return {"jsonrpc": "2.0", "id": req_id, "error": {"code": code, "message": message}}


def describe_response(payload: dict) -> str:
    if "error" in payload:
        return f"id={payload.get('id')} error={payload['error']['code']} {payload['error']['message']}"
    result = payload.get("result")
    if isinstance(result, dict):
        if "serverInfo" in result:
            return f"id={payload.get('id')} result=initialize serverInfo={result['serverInfo']}"
        if "tools" in result:
            return f"id={payload.get('id')} result=tools/list n={len(result['tools'])}"
        if "content" in result:
            return f"id={payload.get('id')} result=tools/call isError={result.get('isError')}"
    return f"id={payload.get('id')} result"


def send(payload: dict) -> None:
    sys.stdout.write(json.dumps(payload, ensure_ascii=False, separators=(",", ":")) + "\n")
    sys.stdout.flush()
    log("send " + describe_response(payload))


def clip(text: str, limit: int) -> tuple[str, bool]:
    if len(text) <= limit:
        return text, False
    return text[:limit], True


TOOLS = [
    {
        "name": "gmp_status",
        "description": (
            "只读查询 Go2Cpp GMP demo 的 debug 端点（GET 127.0.0.1:30201）。"
            "返回原始 JSON；超过 8 KiB 截断并标 truncated=true。"
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "endpoint": {
                    "type": "string",
                    "enum": list(ALLOWED_ENDPOINTS),
                    "description": "要读取的 debug 端点",
                }
            },
            "required": ["endpoint"],
            "additionalProperties": False,
        },
    },
    {
        "name": "run_command",
        "description": (
            "在 server 所在机器执行只读白名单命令（前缀必须匹配 "
            "curl / cmake --build / ls / cat / ss / pgrep / wc / head / tail），"
            "15 秒超时，返回 stdout/stderr/exit_code。"
        ),
        "inputSchema": {
            "type": "object",
            "properties": {
                "command": {"type": "string", "description": "要执行的命令（白名单前缀）"}
            },
            "required": ["command"],
            "additionalProperties": False,
        },
    },
]


class GmpMcpServer:
    def __init__(self, api_key: str) -> None:
        self.api_key = api_key
        self.authorized = False
        # 显式禁用环境代理，保证真的连到本机 30201。
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))

    # ---------- 认证 ----------

    def key_ok(self, supplied: str | None) -> bool:
        if not supplied:
            return False
        return hmac.compare_digest(supplied.encode("utf-8"), self.api_key.encode("utf-8"))

    @staticmethod
    def extract_key(params) -> str | None:
        if not isinstance(params, dict):
            return None
        value = params.get("apiKey")
        if isinstance(value, str) and value:
            return value
        for holder in ("meta", "_meta"):
            meta = params.get(holder)
            if isinstance(meta, dict):
                value = meta.get("apiKey")
                if isinstance(value, str) and value:
                    return value
        return None

    def ensure_authorized(self, params) -> bool:
        if self.authorized:
            return True
        supplied = self.extract_key(params)
        if self.key_ok(supplied):
            self.authorized = True
            return True
        return False

    # ---------- 方法分发 ----------

    def handle(self, msg: dict):
        method = msg.get("method")
        req_id = msg.get("id")
        params = msg.get("params")
        if not isinstance(params, dict):
            params = {}

        if method == "initialize":
            return self.initialize(req_id, params)
        if method == "notifications/initialized":
            log("notification initialized")
            return None
        if method == "ping":
            return {"jsonrpc": "2.0", "id": req_id, "result": {}}
        if method in ("tools/list", "tools/call"):
            if not self.ensure_authorized(params):
                log(f"{method} rejected: unauthorized (id={req_id})")
                return error(req_id, -32001, "unauthorized: invalid or missing apiKey")
            if method == "tools/list":
                log(f"tools/list -> {[t['name'] for t in TOOLS]}")
                return {"jsonrpc": "2.0", "id": req_id, "result": {"tools": TOOLS}}
            return self.call_tool(req_id, params)
        return error(req_id, -32601, f"method not found: {method}")

    def initialize(self, req_id, params: dict):
        supplied = self.extract_key(params)
        if supplied is None:
            log(f"initialize rejected: missing apiKey (id={req_id})")
            return error(req_id, -32001, "unauthorized: missing apiKey")
        if not self.key_ok(supplied):
            log(f"initialize rejected: invalid apiKey (id={req_id})")
            return error(req_id, -32001, "unauthorized: invalid apiKey")
        self.authorized = True
        client = params.get("clientInfo") or {}
        log(
            "initialize accepted: protocolVersion=%r client=%s"
            % (params.get("protocolVersion"), json.dumps(client, ensure_ascii=False))
        )
        return {
            "jsonrpc": "2.0",
            "id": req_id,
            "result": {
                "protocolVersion": PROTOCOL_VERSION,
                "capabilities": {"tools": {"listChanged": False}},
                "serverInfo": {"name": SERVER_NAME, "version": SERVER_VERSION},
                "instructions": (
                    "Read-only GMP observer. gmp_status reads 127.0.0.1:30201 "
                    "debug endpoints; run_command only runs allowlisted read-only commands."
                ),
            },
        }

    def call_tool(self, req_id, params: dict):
        name = params.get("name")
        arguments = params.get("arguments")
        if not isinstance(arguments, dict):
            arguments = {}
        log(f"tools/call name={name!r} argument_keys={sorted(arguments)}")
        try:
            if name == "gmp_status":
                result = self.gmp_status(arguments)
            elif name == "run_command":
                result = self.run_command(arguments)
            else:
                raise ToolError(-32602, f"unknown tool: {name!r}")
        except ToolError as exc:
            log(f"tools/call rejected: code={exc.code} {exc.message}")
            return error(req_id, exc.code, exc.message)
        except Exception as exc:  # 兜底，避免 server 因单个工具崩溃退出
            log(f"tools/call internal error: {exc!r}")
            return error(req_id, -32603, f"internal error: {exc}")
        return {"jsonrpc": "2.0", "id": req_id, "result": result}

    # ---------- 工具实现 ----------

    def gmp_status(self, arguments: dict) -> dict:
        endpoint = arguments.get("endpoint")
        if not isinstance(endpoint, str) or endpoint not in ALLOWED_ENDPOINTS:
            raise ToolError(
                -32602,
                f"endpoint not allowed: {endpoint!r}; allowed: {list(ALLOWED_ENDPOINTS)}",
            )
        url = DEBUG_BASE + endpoint
        started = time.perf_counter()
        try:
            request = urllib.request.Request(
                url,
                headers={"Accept": "application/json", "User-Agent": f"{SERVER_NAME}/{SERVER_VERSION}"},
            )
            with self.opener.open(request, timeout=10) as response:
                body = response.read()
                status = response.status
        except Exception as exc:
            log(f"gmp_status upstream error: url={url} error={exc!r}")
            raise ToolError(-32000, f"upstream GET {url} failed: {exc}") from exc
        elapsed_ms = (time.perf_counter() - started) * 1000.0

        truncated = len(body) > MAX_BODY_BYTES
        raw = body[:MAX_BODY_BYTES] if truncated else body
        text = raw.decode("utf-8", "replace")
        parsed = None
        if not truncated:
            try:
                parsed = json.loads(text)
            except json.JSONDecodeError:
                parsed = None
        structured = {
            "endpoint": endpoint,
            "url": url,
            "http_status": status,
            "bytes": len(body),
            "truncated": truncated,
            "returned_bytes": len(raw),
            "elapsed_ms": round(elapsed_ms, 2),
            "json": parsed,
        }
        log(
            "gmp_status endpoint=%s http=%s bytes=%d truncated=%s returned_bytes=%d elapsed_ms=%.2f"
            % (endpoint, status, len(body), truncated, len(raw), elapsed_ms)
        )
        return {
            "content": [{"type": "text", "text": text}],
            "structuredContent": structured,
            "isError": False,
        }

    def run_command(self, arguments: dict) -> dict:
        command = arguments.get("command")
        if not isinstance(command, str) or not command.strip():
            raise ToolError(-32602, "command must be a non-empty string")
        command = command.strip()
        if not any(command.startswith(prefix) for prefix in ALLOWED_PREFIXES):
            raise ToolError(
                -32602,
                "command not allowed: prefix must be one of "
                + ", ".join(repr(p) for p in ALLOWED_PREFIXES),
            )

        started = time.perf_counter()
        timed_out = False
        try:
            completed = subprocess.run(
                command,
                shell=True,
                capture_output=True,
                text=True,
                timeout=RUN_TIMEOUT_SECONDS,
            )
            stdout = completed.stdout or ""
            stderr = completed.stderr or ""
            exit_code = completed.returncode
        except subprocess.TimeoutExpired as exc:
            timed_out = True
            exit_code = -1
            stdout = exc.stdout or ""
            stderr = exc.stderr or ""
            if isinstance(stdout, bytes):
                stdout = stdout.decode("utf-8", "replace")
            if isinstance(stderr, bytes):
                stderr = stderr.decode("utf-8", "replace")
            stderr += f"\n[mcp] command timed out after {RUN_TIMEOUT_SECONDS}s"
        elapsed_ms = (time.perf_counter() - started) * 1000.0

        stdout, stdout_truncated = clip(stdout, MAX_CAPTURE_CHARS)
        stderr, stderr_truncated = clip(stderr, MAX_CAPTURE_CHARS)
        payload = {
            "command": command,
            "exit_code": exit_code,
            "timed_out": timed_out,
            "stdout": stdout,
            "stderr": stderr,
            "stdout_truncated": stdout_truncated,
            "stderr_truncated": stderr_truncated,
            "elapsed_ms": round(elapsed_ms, 2),
        }
        log(
            "run_command exit_code=%s timed_out=%s stdout_bytes=%d stderr_bytes=%d elapsed_ms=%.2f command=%r"
            % (exit_code, timed_out, len(stdout), len(stderr), elapsed_ms, command[:120])
        )
        return {
            "content": [
                {"type": "text", "text": json.dumps(payload, ensure_ascii=False, indent=2)}
            ],
            "structuredContent": payload,
            "isError": exit_code != 0 or timed_out,
        }


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description="Go2Cpp GMP monitor MCP server (stdio)")
    parser.add_argument("--api-key", default=None, help="API key（默认读 MCP_API_KEY 环境变量）")
    parser.add_argument("--debug-base", default=DEFAULT_DEBUG_BASE, help="GMP debug HTTP 基地址")
    args = parser.parse_args(argv)

    api_key = (args.api_key or os.environ.get("MCP_API_KEY", "")).strip()
    if not api_key:
        log("ERROR: MCP_API_KEY is not configured (set env MCP_API_KEY=... or pass --api-key)")
        log("ERROR: refusing to start without an API key")
        return 2

    global DEBUG_BASE
    DEBUG_BASE = args.debug_base.rstrip("/")

    fingerprint = hashlib.sha256(api_key.encode("utf-8")).hexdigest()[:8]
    log(f"starting name={SERVER_NAME} version={SERVER_VERSION} protocol={PROTOCOL_VERSION}")
    log(f"debug_base={DEBUG_BASE} api_key_sha256={fingerprint} (key 本身不打印)")

    server = GmpMcpServer(api_key)
    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        try:
            msg = json.loads(line)
        except json.JSONDecodeError:
            log(f"parse error: {line[:160]!r}")
            send(error(None, -32700, "parse error"))
            continue
        if not isinstance(msg, dict):
            send(error(None, -32600, "invalid request"))
            continue
        method = msg.get("method")
        req_id = msg.get("id")
        if method is None:
            log(f"recv id={req_id} (response/notification shape)")
        else:
            log(f"recv id={req_id} method={method}")
        response = server.handle(msg)
        if response is not None and req_id is not None:
            send(response)
    log("stdin closed, exiting 0")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        log("interrupted")
        sys.exit(130)
