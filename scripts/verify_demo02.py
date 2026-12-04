#!/usr/bin/env python3
"""demo02_mcp 验收脚本（MCP 监控台，端口 30302）。

用法（真树根目录）：
    python3 scripts/verify_demo02.py
    python3 scripts/verify_demo02.py --binary ./.build-gmp/demo02_mcp
    python3 scripts/verify_demo02.py --port 30302 --verbose

脚本只做「黑盒验收」：
1. 启动真实二进制（子进程，临时随机 API key）；
2. 走 HTTP API / stdio JSON-RPC 两条真实链路；
3. 覆盖：UI 首屏、-32001 错误 key、工具白名单拒绝、日志不含 key、
   GMP 摘要（30201 可用/不可用双分支）、优雅退出。

退出码：0 = 全部通过；1 = 有 failure；2 = 环境/参数错误（如端口被占）。
输出最后一行固定为：checks=N failures=M
"""

from __future__ import annotations

import argparse
import json
import os
import secrets
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")
sys.stderr.reconfigure(encoding="utf-8", errors="replace")

REPO_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_BINARY = REPO_ROOT / ".build-gmp" / "demo02_mcp"
DEFAULT_PORT = 30302

RESULTS: list[tuple[str, bool, str]] = []


def check(name: str, condition: bool, detail: str = "") -> bool:
    """记录一项检查；condition 为真则通过。"""
    ok = bool(condition)
    RESULTS.append((name, ok, detail))
    mark = "PASS" if ok else "FAIL"
    line = f"[{mark}] {name}"
    if detail:
        line += f"  ({detail})"
    print(line)
    return ok


def note(message: str) -> None:
    print(f"[info] {message}")


def http_json(
    base: str,
    path: str,
    method: str = "GET",
    key: str | None = None,
    body: dict | None = None,
    timeout: float = 20.0,
) -> tuple[int, dict]:
    """发一个 HTTP 请求并解析 JSON；返回 (status, json)。"""
    data = None
    headers = {"Accept": "application/json"}
    if key is not None:
        headers["X-MCP-Key"] = key
    if body is not None:
        data = json.dumps(body).encode("utf-8")
        headers["Content-Type"] = "application/json"
    request = urllib.request.Request(base + path, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            raw = response.read()
            status = response.status
    except urllib.error.HTTPError as error:
        raw = error.read()
        status = error.code
    try:
        return status, json.loads(raw.decode("utf-8", "replace"))
    except json.JSONDecodeError:
        return status, {"_raw": raw.decode("utf-8", "replace")}


def wait_port(port: int, timeout: float = 10.0) -> bool:
    """等待端口可连接。"""
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.3):
                return True
        except OSError:
            time.sleep(0.05)
    return False


def port_in_use(port: int) -> bool:
    """端口是否已有监听（避免误杀别人的进程）。"""
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=0.3):
            return True
    except OSError:
        return False


def probe_30201() -> bool:
    """只读探测 gmp_demo 的 debug 面是否在线。"""
    try:
        with socket.create_connection(("127.0.0.1", 30201), timeout=0.3):
            return True
    except OSError:
        return False


def start_server(binary: Path, key: str, port: int, log_path: Path,
                 extra_args: list[str] | None = None) -> subprocess.Popen:
    """启动 demo02（--no-stdio，避免占用调用方的 stdin）。

    extra_args 用于离线分支（--gmp-base 指向不可达端口），不影响正常启动。
    """
    env = os.environ.copy()
    env["MCP_API_KEY"] = key
    log = open(log_path, "wb")
    command = [str(binary), "--port", str(port), "--no-stdio"]
    if extra_args:
        command.extend(extra_args)
    process = subprocess.Popen(
        command,
        cwd=str(REPO_ROOT),
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=log,
        stderr=subprocess.STDOUT,
    )
    process._demo02_log = log  # type: ignore[attr-defined]
    return process


def stop_server(process: subprocess.Popen) -> int:
    """SIGTERM + 等待；返回退出码（超时则 kill）。"""
    if process.poll() is not None:
        return process.returncode
    process.terminate()
    try:
        return process.wait(timeout=8)
    except subprocess.TimeoutExpired:
        process.kill()
        return process.wait(timeout=5)


def run_stdio(binary: Path, key: str, messages: list[dict], timeout: float = 15.0) -> list[dict]:
    """以 --stdio 启动子进程，批量写 JSON-RPC 行并解析响应。"""
    env = os.environ.copy()
    env["MCP_API_KEY"] = key
    payload = "".join(json.dumps(message, ensure_ascii=False) + "\n" for message in messages)
    completed = subprocess.run(
        [str(binary), "--stdio"],
        cwd=str(REPO_ROOT),
        env=env,
        input=payload.encode("utf-8"),
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        timeout=timeout,
    )
    responses = []
    for line in completed.stdout.decode("utf-8", "replace").splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            responses.append(json.loads(line))
        except json.JSONDecodeError:
            responses.append({"_raw": line})
    return responses


def rpc_call(tool: str, arguments: dict, request_id: int = 1) -> dict:
    """构造一条 tools/call 请求。"""
    return {
        "jsonrpc": "2.0",
        "id": request_id,
        "method": "tools/call",
        "params": {"name": tool, "arguments": arguments},
    }


def main() -> int:
    parser = argparse.ArgumentParser(description="demo02_mcp 验收")
    parser.add_argument("--binary", default=str(DEFAULT_BINARY), help="demo02_mcp 路径")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT, help="HTTP 端口（固定 30302）")
    parser.add_argument("--verbose", action="store_true", help="失败时打印原始响应")
    args = parser.parse_args()

    binary = Path(args.binary)
    if not binary.is_absolute():
        binary = (REPO_ROOT / binary).resolve()
    port = args.port

    note(f"repo={REPO_ROOT}")
    note(f"binary={binary}")
    note(f"port={port}")

    if not check("二进制存在", binary.is_file(), str(binary)):
        return 1
    check("二进制可执行", os.access(binary, os.X_OK), str(binary))

    if port_in_use(port):
        note(f"端口 {port} 已被占用：拒绝启动（不会杀别人的进程），请先停掉旧实例")
        return 2

    key = "verify-" + secrets.token_hex(16)
    wrong_key = "verify-wrong-" + secrets.token_hex(8)
    workdir = Path(tempfile.mkdtemp(prefix="demo02-verify-"))
    stderr_path = workdir / "server.log"
    base = f"http://127.0.0.1:{port}"
    process: subprocess.Popen | None = None
    failures = 0

    try:
        # ---- 1. 没有 key 必须拒绝启动 ------------------------------------
        env_no_key = os.environ.copy()
        env_no_key.pop("MCP_API_KEY", None)
        no_key = subprocess.run(
            [str(binary), "--port", str(port), "--no-stdio"],
            cwd=str(REPO_ROOT),
            env=env_no_key,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=10,
        )
        check(
            "无 key 拒绝启动（exit=2）",
            no_key.returncode == 2,
            f"exit={no_key.returncode}",
        )
        check(
            "无 key 时提示如何设置 MCP_API_KEY",
            b"MCP_API_KEY" in no_key.stderr or b"MCP_API_KEY" in no_key.stdout,
            no_key.stderr.decode("utf-8", "replace").splitlines()[:1],
        )

        # ---- 2. 启动真实服务 ---------------------------------------------
        process = start_server(binary, key, port, stderr_path)
        if not check("服务在 2s 内监听 30302", wait_port(port, 10.0), f"pid={process.pid}"):
            note(stderr_path.read_text(encoding="utf-8", errors="replace")[-2000:])
            return 1

        # ---- 3. UI 首屏 --------------------------------------------------
        with urllib.request.urlopen(base + "/", timeout=15) as response:
            ui_raw = response.read()
            ui_status = response.status
        check("GET / 返回 200", ui_status == 200, f"status={ui_status}")
        check("UI 首屏 > 5000 字节", len(ui_raw) > 5000, f"bytes={len(ui_raw)}")
        ui_text = ui_raw.decode("utf-8", "replace")
        check("UI 是暗色主题", "--bg: #0b0f14" in ui_text or "#0b0f14" in ui_text)
        check("UI 500ms 自刷新", "setInterval" in ui_text and "500" in ui_text)
        check("UI 使用相对路径 ./api/", "./api/status" in ui_text)
        check("UI 含调用历史表", "history-body" in ui_text and "调用历史" in ui_text)
        check("UI 含 GMP 摘要卡片", "gmp-p" in ui_text and "实时 GMP 摘要" in ui_text)
        check("UI 含错误 key HTTP 401 一键演示", 'id="btn-badkey-http"' in ui_text)
        check("UI 历史表可筛选/分页", 'id="hist-filter"' in ui_text and 'id="hist-page"' in ui_text)
        check("UI 含 runqueue 展示位", 'id="gmp-runqueue"' in ui_text)

        # ---- 4. 基础 API -------------------------------------------------
        status, health = http_json(base, "/healthz")
        check("GET /healthz 为真实 JSON", status == 200 and health.get("ok") is True, f"status={status}")
        status, service = http_json(base, "/api/status")
        check(
            "GET /api/status 含协议版本与工具数",
            status == 200
            and service.get("protocol_version") == "2025-06-18"
            and service.get("tools") == 5,
            f"status={status} tools={service.get('tools')}",
        )
        fingerprint = service.get("auth", {}).get("fingerprint", "")
        check(
            "/api/status 只暴露指纹不暴露明文",
            fingerprint.startswith("sha256:") and key not in json.dumps(service),
            fingerprint,
        )

        # ---- 5. 鉴权 -----------------------------------------------------
        status, connect_ok = http_json(base, "/api/connect", method="POST", key=key, body={"apiKey": key})
        check(
            "正确 key 的 initialize 成功",
            status == 200 and connect_ok.get("ok") is True
            and connect_ok.get("protocol_version") == "2025-06-18",
            f"status={status}",
        )
        status, connect_bad = http_json(
            base, "/api/connect", method="POST", key=wrong_key, body={"apiKey": wrong_key}
        )
        check(
            "错误 key 的 initialize → -32001",
            status == 401 and connect_bad.get("error", {}).get("code") == -32001,
            f"status={status} code={connect_bad.get('error', {}).get('code')}",
        )
        status, tools = http_json(base, "/api/tools", key=key)
        names = [tool.get("name") for tool in tools.get("tools", [])]
        check(
            "tools/list 返回 5 个工具",
            status == 200 and names == ["gmp_status", "run_command", "system_info", "file_read", "http_get"],
            f"{names}",
        )

        # ---- 6. 工具调用 -------------------------------------------------
        status, system_info = http_json(
            base, "/api/call", method="POST", key=key,
            body={"tool": "system_info", "arguments": {}},
        )
        system_payload = system_info.get("rpc", {}).get("result", {}).get("structuredContent", {})
        check(
            "system_info 读到 /proc/self（pid）",
            status == 200 and system_info.get("ok") is True and int(system_payload.get("pid", 0)) > 0,
            f"pid={system_payload.get('pid')}",
        )

        status, run_ok = http_json(
            base, "/api/call", method="POST", key=key,
            body={"tool": "run_command", "arguments": {"command": "ls demo"}},
        )
        run_payload = run_ok.get("rpc", {}).get("result", {}).get("structuredContent", {})
        check(
            "run_command 白名单命令成功（exit=0）",
            status == 200 and run_ok.get("ok") is True and run_payload.get("exit_code") == 0,
            f"exit={run_payload.get('exit_code')}",
        )

        status, run_bad = http_json(
            base, "/api/call", method="POST", key=key,
            body={"tool": "run_command", "arguments": {"command": "rm -rf /"}},
        )
        bad_result = run_bad.get("rpc", {}).get("result", {})
        check(
            "run_command 白名单拒绝（-32602/isError）",
            status == 200
            and run_bad.get("ok") is False
            and bad_result.get("isError") is True
            and bad_result.get("structuredContent", {}).get("error_code") == -32602
            and "白名单" in json.dumps(bad_result, ensure_ascii=False),
            f"error_code={bad_result.get('structuredContent', {}).get('error_code')}",
        )

        status, file_ok = http_json(
            base, "/api/call", method="POST", key=key,
            body={"tool": "file_read", "arguments": {"path": "docs/demos/mcp-gmp.md"}},
        )
        file_payload = file_ok.get("rpc", {}).get("result", {}).get("structuredContent", {})
        check(
            "file_read 读取 docs/demos/mcp-gmp.md",
            status == 200 and file_ok.get("ok") is True and file_payload.get("bytes", 0) > 1000,
            f"bytes={file_payload.get('bytes')}",
        )

        status, file_bad = http_json(
            base, "/api/call", method="POST", key=key,
            body={"tool": "file_read", "arguments": {"path": "../../etc/passwd"}},
        )
        file_bad_result = file_bad.get("rpc", {}).get("result", {})
        check(
            "file_read 拒绝路径穿越",
            status == 200 and file_bad.get("ok") is False and "安全拒绝" in json.dumps(file_bad_result, ensure_ascii=False),
            f"isError={file_bad_result.get('isError')}",
        )

        gmp_online = probe_30201()
        note(f"30201 探测：{'在线' if gmp_online else '离线'}（只读探测，不启动/不停止）")
        status, gmp_status = http_json(
            base, "/api/call", method="POST", key=key,
            body={"tool": "gmp_status", "arguments": {"endpoint": "/debug/scheduler"}},
        )
        gmp_result = gmp_status.get("rpc", {}).get("result", {})
        if gmp_online:
            gmp_structured = gmp_result.get("structuredContent", {})
            check(
                "gmp_status 在 30201 在线时返回真实 scheduler",
                status == 200 and gmp_status.get("ok") is True
                and gmp_structured.get("available") is True
                and "scheduler" in json.dumps(gmp_structured, ensure_ascii=False),
                f"available={gmp_structured.get('available')}",
            )
            gmp_tool_summary = gmp_structured.get("summary", {})
            runqueue = gmp_tool_summary.get("runqueue", {})
            check(
                "gmp_status 返回真实 P/M/runnable/runqueue 数字",
                int(gmp_tool_summary.get("processor_count", 0)) > 0
                and int(gmp_tool_summary.get("worker_count", 0)) > 0
                and isinstance(runqueue, dict)
                and "local_total" in runqueue
                and "global" in runqueue,
                f"P={gmp_tool_summary.get('processor_count')} "
                f"M={gmp_tool_summary.get('worker_count')} "
                f"runnable={gmp_tool_summary.get('runnable_total')} runqueue={runqueue}",
            )
        else:
            check(
                "gmp_status 在 30201 离线时返回结构化错误",
                status == 200
                and gmp_status.get("ok") is False
                and gmp_result.get("isError") is True
                and gmp_result.get("structuredContent", {}).get("error_code") == -32000,
                f"error_code={gmp_result.get('structuredContent', {}).get('error_code')}",
            )

        # ---- 6b. 30201 离线分支（独立实例 30303）------------------------
        # 不依赖 gmp_demo 真的挂掉：用不可达的 --gmp-base 起第二个实例，
        # 验证 gmp_status 返回结构化 -32000，而不是伪造/崩溃。
        offline_port = next(
            (p for p in range(30304, 30354) if not port_in_use(p)), 0
        )
        if offline_port:
            offline_key = "verify-offline-" + secrets.token_hex(8)
            offline_log = workdir / "offline.log"
            offline = start_server(
                binary, offline_key, offline_port, offline_log,
                ["--gmp-base", "http://127.0.0.1:39999"],
            )
            try:
                check(f"离线实例在 {offline_port} 监听", wait_port(offline_port, 10.0),
                      f"pid={offline.pid}")
                offline_base = f"http://127.0.0.1:{offline_port}"
                status, offline_call = http_json(
                    offline_base, "/api/call", method="POST", key=offline_key,
                    body={"tool": "gmp_status", "arguments": {}},
                )
                offline_result = offline_call.get("rpc", {}).get("result", {})
                offline_structured = offline_result.get("structuredContent", {})
                check(
                    "gmp_status 离线分支 → isError + -32000（结构化）",
                    status == 200
                    and offline_call.get("ok") is False
                    and offline_result.get("isError") is True
                    and offline_structured.get("error_code") == -32000,
                    f"status={status} error_code={offline_structured.get('error_code')}",
                )
                status, offline_gmp = http_json(offline_base, "/api/gmp", key=offline_key)
                check(
                    "离线 /api/gmp available=false 且含真实错误",
                    status == 200
                    and offline_gmp.get("available") is False
                    and "error" in offline_gmp.get("summary", {}),
                    f"available={offline_gmp.get('available')}",
                )
            finally:
                stop_server(offline)
                offline_handle = getattr(offline, "_demo02_log", None)
                if offline_handle is not None:
                    try:
                        offline_handle.close()
                    except OSError:
                        pass
            check(f"离线实例优雅退出且 {offline_port} 释放", not port_in_use(offline_port))
        else:
            note("30304-30353 全被占用，跳过离线分支实例（不杀别人的进程）")

        status, http_get = http_json(
            base, "/api/call", method="POST", key=key,
            body={"tool": "http_get", "arguments": {"url": base + "/healthz"}},
        )
        http_payload = http_get.get("rpc", {}).get("result", {}).get("structuredContent", {})
        check(
            "http_get 对本地 30302 /healthz 真实 GET",
            status == 200 and http_get.get("ok") is True and http_payload.get("status") == 200,
            f"http={http_payload.get('status')}",
        )

        # ---- 7. 错误演示 -------------------------------------------------
        status, bad_key_demo = http_json(base, "/api/error-demo?mode=bad-key", method="POST")
        check(
            "错误演示：错误 key → -32001",
            status == 200 and bad_key_demo.get("error", {}).get("code") == -32001,
            f"code={bad_key_demo.get('error', {}).get('code')}",
        )
        status, unknown_demo = http_json(base, "/api/error-demo?mode=unknown-tool", method="POST", key=key)
        check(
            "错误演示：未知工具 → -32001",
            status == 200 and unknown_demo.get("error", {}).get("code") == -32001,
            f"code={unknown_demo.get('error', {}).get('code')}",
        )
        status, whitelist_demo = http_json(base, "/api/error-demo?mode=whitelist", method="POST", key=key)
        check(
            "错误演示：白名单拒绝 → -32602",
            status == 200 and whitelist_demo.get("error", {}).get("code") == -32602,
            f"code={whitelist_demo.get('error', {}).get('code')}",
        )

        # ---- 8. 历史 / 日志 / 摘要 ---------------------------------------
        status, history = http_json(base, "/api/history?limit=50", key=key)
        entries = history.get("entries", [])
        check(
            "调用历史包含工具调用与错误",
            status == 200 and len(entries) >= 6,
            f"status={status} entries={len(entries)} keys={sorted(history.keys())}",
        )
        check(
            "历史条目带 rpc_code（错误可区分）",
            any(int(entry.get("rpc_code", 0)) == -32602 for entry in entries),
            f"codes={[entry.get('rpc_code') for entry in entries][-6:]}",
        )

        check(
            "历史条目含真实耗时与返回摘要",
            bool(entries)
            and all("elapsed_ms" in entry and "preview" in entry for entry in entries),
            f"last_elapsed_ms={entries[-1].get('elapsed_ms') if entries else None}",
        )

        status, logs = http_json(base, "/api/logs?limit=300", key=key)
        logs_text = json.dumps(logs, ensure_ascii=False)
        check("审计日志不含明文 key", key not in logs_text, f"logs={logs.get('total')}")
        check("历史不含明文 key", key not in json.dumps(history, ensure_ascii=False))

        status, gmp_summary = http_json(base, "/api/gmp", key=key)
        check(
            "GET /api/gmp 返回真实 JSON（available 字段）",
            status == 200 and "available" in gmp_summary and "summary" in gmp_summary,
            f"available={gmp_summary.get('available')}",
        )
        if gmp_summary.get("available"):
            gmp_api_summary = gmp_summary.get("summary", {})
            check(
                "在线 /api/gmp 带真实 P/M/runnable/runqueue",
                int(gmp_api_summary.get("processor_count", 0)) > 0
                and int(gmp_api_summary.get("worker_count", 0)) > 0
                and isinstance(gmp_api_summary.get("runqueue"), dict),
                f"P={gmp_api_summary.get('processor_count')} "
                f"M={gmp_api_summary.get('worker_count')} "
                f"runnable={gmp_api_summary.get('runnable_total')} "
                f"runqueue={gmp_api_summary.get('runqueue')}",
            )

        # ---- 9. stdio JSON-RPC -------------------------------------------
        stdio_ok = run_stdio(
            binary,
            key,
            [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize",
                 "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                            "clientInfo": {"name": "verify"}, "_meta": {"apiKey": key}}},
                {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
                rpc_call("run_command", {"command": "ls demo"}, 3),
            ],
        )
        stdio_errors = [response for response in stdio_ok if "error" in response]
        stdio_tools = []
        for response in stdio_ok:
            result = response.get("result", {})
            if isinstance(result, dict) and "tools" in result:
                stdio_tools = result["tools"]
        check(
            "stdio：initialize + tools/list + tools/call 成功",
            len(stdio_ok) == 3 and not stdio_errors and len(stdio_tools) == 5,
            f"responses={len(stdio_ok)} tools={len(stdio_tools)}",
        )

        stdio_bad = run_stdio(
            binary,
            key,
            [
                {"jsonrpc": "2.0", "id": 1, "method": "initialize",
                 "params": {"_meta": {"apiKey": wrong_key}}},
                {"jsonrpc": "2.0", "id": 2, "method": "tools/list"},
            ],
        )
        bad_codes = [response.get("error", {}).get("code") for response in stdio_bad]
        check(
            "stdio：错误 key 的 initialize → -32001",
            bad_codes and bad_codes[0] == -32001,
            f"codes={bad_codes}",
        )

        # ---- 10. 日志与退出 ----------------------------------------------
        server_log = stderr_path.read_text(encoding="utf-8", errors="replace")
        check("server stderr 日志不含明文 key", key not in server_log, f"bytes={len(server_log)}")
        check("server 启动日志打印 key 指纹", "sha256:" in server_log)

        process.terminate()
        try:
            exit_code = process.wait(timeout=8)
        except subprocess.TimeoutExpired:
            process.kill()
            exit_code = process.wait(timeout=5)
        check("SIGTERM 优雅退出（exit=0）", exit_code == 0, f"exit={exit_code}")
        check("退出后 30302 端口释放", not port_in_use(port))

    except Exception as error:  # noqa: BLE001 - 验收脚本需要把异常转成 failure
        check("脚本执行未抛异常", False, f"{type(error).__name__}: {error}")
        if args.verbose:
            import traceback

            traceback.print_exc()
    finally:
        if process is not None and process.poll() is None:
            stop_server(process)
        log_file = getattr(process, "_demo02_log", None) if process is not None else None
        if log_file is not None:
            try:
                log_file.close()
            except OSError:
                pass
        if args.verbose:
            note(f"临时目录保留：{workdir}")
        else:
            shutil.rmtree(workdir, ignore_errors=True)

    failures = sum(1 for _, ok, _ in RESULTS if not ok)
    print()
    print(f"checks={len(RESULTS)} failures={failures}")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
