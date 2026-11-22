#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tunnel-server + tunnel-client 配对启动器（Linux / Windows 通用）。

隧道两端是「前台服务端 + 连入客户端」：单独直跑必然失败（client 连不上、
server 等不到注册）。本脚本按固定顺序配对拉起并做端到端验证：

1. 选 control / public / local 三个空闲端口，起本地 HTTP 目标
   （`/` 返回 200 + `tunnel-pair-ok`，其它路径 404）；
2. 后台启动 tunnel-server，TCP 轮询 control 端口，**最多等 5s**；
3. 启动 tunnel-client 连入，**最多等 60s** 直到公网 URL
   `http://127.0.0.1:<public>/<subdomain>/` 返回 200 且 body 匹配；
4. 验证未知路径 404 透传（服务端默认剥掉 `/<subdomain>` 前缀）；
5. 无论成败都终止 client / server，记录两端 rc 与日志尾部；server 最后 kill。

验收判据：脚本自身 rc=0 + 公网 URL 200。Windows 下 launcher 用
TerminateProcess 收尾，两端被强制终止后的 rc=1 属预期（C++ 进程只在
Linux 的 SIGTERM 下能优雅退出为 0），脚本会把实际 rc 打印出来。

用法：
  python3 tests/tunnel/run_pair.py --build-dir .build-p204
  python tests/tunnel/run_pair.py --build-dir E:\\CodexWorkspace\\Go2Cpp-sync\\build-mingw13b \\
      --mingw-bin D:\\mingw64-13\\mingw64\\bin

退出码：0 = 配对成功；1 = 配对失败；2 = 参数/文件缺失。
"""

from __future__ import annotations

import argparse
import http.server
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

_IS_WINDOWS = os.name == "nt"
_BODY = b"tunnel-pair-ok\n"
_SERVER_READY_TIMEOUT = 5.0
_CLIENT_TIMEOUT = 60.0


class _TargetHandler(http.server.BaseHTTPRequestHandler):
    """本地目标：`/` 返回 200，其它路径 404（用于透传验证）。"""

    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler 接口
        if self.path in ("/", "/index.html"):
            payload = _BODY
            status = 200
        else:
            payload = b"local-not-found\n"
            status = 404
        self.send_response(status)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, *_args) -> None:
        return


def _log(message: str) -> None:
    print(f"[pair] {message}", flush=True)


def _free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _find_exe(build_dir: Path, name: str) -> Path | None:
    suffix = ".exe" if _IS_WINDOWS else ""
    candidate = build_dir / f"{name}{suffix}"
    if candidate.is_file():
        return candidate
    # MSVC 多配置生成器：Release/ 或 Debug/ 子目录
    for sub in sorted(build_dir.glob("*")):
        if sub.is_dir() and (sub / f"{name}{suffix}").is_file():
            return sub / f"{name}{suffix}"
    return None


def _wait_listen(port: int, timeout: float, proc: subprocess.Popen) -> bool:
    """轮询 TCP 端口；server 提前退出或超时都算失败。"""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc.poll() is not None:
            return False
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.2):
                return True
        except OSError:
            time.sleep(0.05)
    return False


def _http_get(url: str, timeout: float = 2.0) -> tuple[int | None, bytes]:
    try:
        with urllib.request.urlopen(url, timeout=timeout) as response:
            return response.status, response.read(256)
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read(256)
    except Exception:  # noqa: BLE001 - 轮询阶段连接失败属正常
        return None, b""


def _wait_online(url: str, timeout: float, client: subprocess.Popen):
    """等待公网 URL 200；client 提前退出立即返回失败。"""
    deadline = time.monotonic() + timeout
    status, body = None, b""
    while time.monotonic() < deadline:
        if client.poll() is not None:
            return status, body, False
        status, body = _http_get(url)
        if status == 200 and _BODY.strip() in body:
            return status, body, True
        time.sleep(0.1)
    return status, body, False


def _tail(path: Path, lines: int = 8) -> str:
    try:
        text = path.read_text(encoding="utf-8", errors="replace").strip()
    except OSError:
        return "<无日志>"
    rows = text.splitlines()
    return "\n".join(rows[-lines:]) if rows else "<空日志>"


def _stop(proc: subprocess.Popen | None) -> int | None:
    """终止进程并返回 rc；None 表示进程未启动。"""
    if proc is None:
        return None
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                _log("warn: 进程无法终止")
    return proc.returncode


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="tunnel-server + tunnel-client 配对启动器")
    parser.add_argument(
        "--build-dir",
        default=os.environ.get("GO2CPP_BUILD_DIR"),
        help="构建目录（含 tunnel-server / tunnel-client）",
    )
    parser.add_argument("--server-exe", default=None, help="显式指定 tunnel-server 路径")
    parser.add_argument("--client-exe", default=None, help="显式指定 tunnel-client 路径")
    parser.add_argument(
        "--mingw-bin",
        default=os.environ.get("MINGW_BIN"),
        help="Windows 上 MinGW DLL 目录（加入 PATH 头部）",
    )
    parser.add_argument(
        "--server-ready-timeout",
        type=float,
        default=_SERVER_READY_TIMEOUT,
        help="server control 端口就绪上限（秒，默认 5）",
    )
    parser.add_argument(
        "--client-timeout",
        type=float,
        default=_CLIENT_TIMEOUT,
        help="client 上线等待上限（秒，默认 60）",
    )
    parser.add_argument("--control-port", type=int, default=0, help="0 = 自动选空闲端口")
    parser.add_argument("--public-port", type=int, default=0, help="0 = 自动选空闲端口")
    parser.add_argument("--local-port", type=int, default=0, help="0 = 自动选空闲端口")
    parser.add_argument("--subdomain", default="shop", help="客户端申请的子域名")
    parser.add_argument("--keep-logs", action="store_true", help="保留两端日志文件")
    args = parser.parse_args(argv)

    build_dir = Path(args.build_dir).expanduser().resolve() if args.build_dir else None
    server_exe = Path(args.server_exe).expanduser() if args.server_exe else None
    client_exe = Path(args.client_exe).expanduser() if args.client_exe else None
    if build_dir is None and (server_exe is None or client_exe is None):
        parser.error("需要 --build-dir，或同时给 --server-exe / --client-exe")
    if server_exe is None:
        server_exe = _find_exe(build_dir, "tunnel-server")
    if client_exe is None:
        client_exe = _find_exe(build_dir, "tunnel-client")
    if server_exe is None or not server_exe.is_file():
        _log(f"FAIL 找不到 tunnel-server（build_dir={build_dir}）")
        return 2
    if client_exe is None or not client_exe.is_file():
        _log(f"FAIL 找不到 tunnel-client（build_dir={build_dir}）")
        return 2

    control_port = args.control_port or _free_port()
    public_port = args.public_port or _free_port()
    local_port = args.local_port or _free_port()

    env = dict(os.environ)
    path_parts: list[str] = []
    if args.mingw_bin:
        path_parts.append(str(Path(args.mingw_bin)))
    default_mingw = Path(r"D:\mingw64-13\mingw64\bin")
    if _IS_WINDOWS and default_mingw.is_dir():
        path_parts.append(str(default_mingw))
        env.setdefault("MINGW_BIN", str(default_mingw))
    path_parts.append(str(server_exe.parent))
    env["PATH"] = os.pathsep.join(path_parts + [env.get("PATH", "")])

    log_dir = Path(tempfile.mkdtemp(prefix="tunnel-pair-"))
    server_log = log_dir / "server.log"
    client_log = log_dir / "client.log"
    server_out = client_out = None

    local_http: http.server.ThreadingHTTPServer | None = None
    server: subprocess.Popen | None = None
    client: subprocess.Popen | None = None
    outcome = 1
    server_rc: int | None = None
    client_rc: int | None = None
    try:
        # step1: 本地目标服务（隧道后端）
        local_http = http.server.ThreadingHTTPServer(("127.0.0.1", local_port), _TargetHandler)
        threading.Thread(target=local_http.serve_forever, daemon=True).start()
        _log(f"local target : http://127.0.0.1:{local_port}/ -> 200 tunnel-pair-ok")

        # step2: server 先起（后台）
        server_out = server_log.open("wb")
        server = subprocess.Popen(
            [
                str(server_exe),
                "--control-host", "127.0.0.1",
                "--public-host", "127.0.0.1",
                "--display-host", "127.0.0.1",
                "--control-port", str(control_port),
                "--public-port", str(public_port),
            ],
            cwd=str(server_exe.parent),
            stdout=server_out,
            stderr=subprocess.STDOUT,
            env=env,
        )
        _log(f"server start : {server_exe.name} control={control_port} public={public_port}")

        # step3: control 端口就绪探测（最多 5s）
        ready_started = time.monotonic()
        if not _wait_listen(control_port, args.server_ready_timeout, server):
            _log(f"FAIL server control 端口 {control_port} 在 "
                 f"{args.server_ready_timeout:g}s 内未就绪（rc={server.poll()}）")
            _log(f"server 日志尾部:\n{_tail(server_log)}")
            return 1
        _log(f"server ready : control {control_port} 就绪（{time.monotonic() - ready_started:.2f}s）")

        # step4: client 连入
        client_out = client_log.open("wb")
        client = subprocess.Popen(
            [
                str(client_exe),
                "--server", f"127.0.0.1:{control_port}",
                "--local", f"127.0.0.1:{local_port}",
                "--subdomain", args.subdomain,
            ],
            cwd=str(client_exe.parent),
            stdout=client_out,
            stderr=subprocess.STDOUT,
            env=env,
        )
        _log(f"client start : {client_exe.name} --server 127.0.0.1:{control_port} "
             f"--local 127.0.0.1:{local_port}")

        # step5: 公网 URL 探测（最多 60s）
        url = f"http://127.0.0.1:{public_port}/{args.subdomain}/"
        online_started = time.monotonic()
        status, body, ok = _wait_online(url, args.client_timeout, client)
        if not ok:
            _log(f"FAIL GET {url} -> {status} body={body[:80]!r} "
                 f"（{time.monotonic() - online_started:.2f}s，client rc={client.poll()}）")
            _log(f"server 日志尾部:\n{_tail(server_log)}")
            _log(f"client 日志尾部:\n{_tail(client_log)}")
            return 1
        _log(f"online       : GET {url} -> 200 body={body.strip().decode()} "
             f"（{time.monotonic() - online_started:.2f}s）")

        # step6: 404 透传（子域名前缀剥离）
        missing_url = f"http://127.0.0.1:{public_port}/{args.subdomain}/missing"
        missing_status, _ = _http_get(missing_url, timeout=5.0)
        if missing_status != 404:
            _log(f"FAIL GET {missing_url} -> {missing_status}（期望本地 404 透传）")
            _log(f"client 日志尾部:\n{_tail(client_log)}")
            return 1
        _log(f"passthrough  : GET {missing_url} -> 404（本地 404 正确透传）")
        outcome = 0
    finally:
        # step7: 收尾——client 先停，server 最后 kill，记录两端 rc
        client_rc = _stop(client)
        server_rc = _stop(server)
        for stream in (server_out, client_out):
            if stream is not None:
                stream.close()
        if local_http is not None:
            local_http.shutdown()
            local_http.server_close()

    _log(f"server 日志尾部:\n{_tail(server_log)}")
    _log(f"client 日志尾部:\n{_tail(client_log)}")
    _log(f"rc           : server={server_rc}（由 launcher 终止） client={client_rc}（由 launcher 终止）")
    if args.keep_logs:
        _log(f"日志目录: {log_dir}")
    else:
        shutil.rmtree(log_dir, ignore_errors=True)
    _log("PASS rc=0" if outcome == 0 else "FAIL rc=1")
    return outcome


if __name__ == "__main__":
    sys.exit(main())
