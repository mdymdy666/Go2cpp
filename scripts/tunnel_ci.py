#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tunnel 一键回归：构建 → ctest → 明文/TLS 冒烟 → 1000 并发 smoke → 安全门禁。

把 tunnel 的分散验证串成一条命令（Linux 优先）：

  1. 构建：cmake -S . -B .build-tunnel-ci -DGO2CPP_WITH_TLS=ON +
     ninja tunnel_server tunnel_client go2cpp_tunnel_test
     （另补 go2cpp_tunnel_api_test，保证 `ctest -R tunnel` 不会 Not Run）；
  2. ctest：ctest --test-dir .build-tunnel-ci -R tunnel --output-on-failure；
  3. 冒烟：tests/tunnel/run_pair.py --build-dir <build>（明文）+ --tls 各 1 次；
  4. 并发 smoke：1000 条并发短连接，成功率 ≥ 99%（--quick 跳过）；
  5. 安全门禁：
       ① 空 token 启动 → 非 0 退出 + 「必须提供 --token」提示；
       ② 同名二次注册 → 服务端日志出现 "already in use"；
       ③ --data-conns 2 → 服务端日志「明文 token 兼容路径」计数 = 0；
  6. 输出 PASS/FAIL 汇总表 + 失败诊断（退出码 / 日志尾部），退出码 0/1。

端口全部用系统临时端口（bind(0)）隔离，子进程在 finally 中统一回收；日志目录
默认失败保留、成功删除。

用法（仓库根，Linux/WSL）：

  python3 scripts/tunnel_ci.py                 # 全量（含 1000 并发）
  python3 scripts/tunnel_ci.py --quick         # 跳过 1000 并发
  python3 scripts/tunnel_ci.py --build-dir .build-tunnel-ci --jobs 12

Windows：本脚本的 TLS 冒烟、并发与门禁按 Linux 语义编写，Windows 侧只支持
「用 run_pair.py 执行端到端冒烟」（脚本检测到 Windows 会打印说明并退出 2），
详见 docs/modules/tunnel.md 的「一键回归」小节。

退出码：0 = 全部 PASS（允许 --quick 的 SKIP）；1 = 有失败项；2 = 参数/环境错误。
"""

from __future__ import annotations

import argparse
import collections
import concurrent.futures
import http.server
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
from dataclasses import dataclass
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

_REPO = Path(__file__).resolve().parents[1]
_BUILD_NAME = ".build-tunnel-ci"
_BODY = b"tunnel-ci-ok\n"
_READY_TIMEOUT = 10.0
_ONLINE_TIMEOUT = 60.0
_CONNECT_TIMEOUT = 15.0
_REQUEST_TIMEOUT = 30.0
_CONCURRENCY_TIMEOUT = 240.0


def _log(message: str) -> None:
    print(f"[tunnel-ci] {message}", flush=True)


# ---------------------------------------------------------------------------
# 基础工具
# ---------------------------------------------------------------------------

def _free_port() -> int:
    """让内核分配一个空闲 TCP 端口（释放后立即用于子进程，存在极小竞态）。"""
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _free_ports(count: int) -> list[int]:
    """一次取 count 个互不相同的空闲端口。"""
    ports: list[int] = []
    guard = 0
    while len(ports) < count and guard < 200:
        guard += 1
        port = _free_port()
        if port not in ports:
            ports.append(port)
    if len(ports) < count:
        raise RuntimeError(f"无法分配 {count} 个空闲端口")
    return ports


def _wait_listen(host: str, port: int, timeout: float,
                 proc: subprocess.Popen | None = None) -> bool:
    """轮询 TCP 端口；proc 提前退出或超时都算失败。"""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if proc is not None and proc.poll() is not None:
            return False
        try:
            with socket.create_connection((host, port), timeout=0.2):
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


def _read_text(path: Path | None) -> str:
    if path is None:
        return ""
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""


def _tail(path: Path | None, lines: int = 15) -> str:
    text = _read_text(path).strip()
    if not text:
        return "<无日志>"
    return "\n".join(text.splitlines()[-lines:])


def _tail_text(text: str, lines: int = 20) -> str:
    rows = text.strip().splitlines()
    return "\n".join(rows[-lines:]) if rows else "<空输出>"


def _stop_proc(proc: subprocess.Popen | None, label: str) -> int | None:
    """terminate → 等待 → kill；返回退出码（None 表示未启动）。"""
    if proc is None:
        return None
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            proc.kill()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                _log(f"warn: {label} 无法终止，请手动检查残留进程")
    return proc.returncode


def _run_capture(cmd: list[str], *, timeout: float,
                 cwd: Path | str | None = None,
                 env: dict[str, str] | None = None) -> tuple[int | None, str, bool]:
    """运行命令并捕获合并输出；超时或 Ctrl-C 时杀掉子进程，避免残留。"""
    try:
        proc = subprocess.Popen(
            cmd, cwd=str(cwd) if cwd is not None else None, env=env,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            text=True, encoding="utf-8", errors="replace",
        )
    except OSError as exc:
        return None, f"启动失败: {exc}", False
    try:
        output, _ = proc.communicate(timeout=timeout)
        return proc.returncode, output or "", False
    except subprocess.TimeoutExpired as exc:
        _stop_proc(proc, Path(cmd[0]).name)
        partial = exc.output or ""
        if isinstance(partial, bytes):
            partial = partial.decode("utf-8", errors="replace")
        return None, partial, True
    except KeyboardInterrupt:
        _stop_proc(proc, Path(cmd[0]).name)
        raise


def _clean_env() -> dict[str, str]:
    """清掉外部 GO2CPP_TUNNEL_*（避免真实 TLS 配置污染本机回归）。"""
    env = dict(os.environ)
    for key in list(env):
        if key.startswith("GO2CPP_TUNNEL_"):
            del env[key]
    return env


def _resolve_exe(build_dir: Path, name: str) -> Path | None:
    for candidate in (build_dir / name, build_dir / "Release" / name,
                      build_dir / "Debug" / name):
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    return None


def _find_generator(build_dir: Path) -> str | None:
    """读取已有 CMakeCache 的 generator；没有缓存返回 None。"""
    cache = build_dir / "CMakeCache.txt"
    try:
        for line in cache.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith("CMAKE_GENERATOR:INTERNAL="):
                return line.split("=", 1)[1].strip()
    except OSError:
        return None
    return None


def _git_head() -> str:
    try:
        proc = subprocess.run(
            ["git", "-C", str(_REPO), "log", "-1", "--format=%h %s"],
            capture_output=True, text=True, encoding="utf-8",
            errors="replace", timeout=10,
        )
        if proc.returncode == 0:
            return proc.stdout.strip()
    except (OSError, subprocess.TimeoutExpired):
        pass
    return "<未知>"


# ---------------------------------------------------------------------------
# 内置本地目标（并发 smoke / 安全门禁用）
# ---------------------------------------------------------------------------

class _TargetHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self) -> None:  # noqa: N802 - BaseHTTPRequestHandler 接口
        if self.path in ("/", "/index.html"):
            status, payload = 200, _BODY
        else:
            status, payload = 404, b"tunnel-ci-not-found\n"
        self.send_response(status)
        self.send_header("Content-Type", "text/plain; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, *_args) -> None:
        return


# ---------------------------------------------------------------------------
# 配对拉起 server + client（并发与门禁复用）
# ---------------------------------------------------------------------------

class Pair:
    """起本地 target + tunnel-server + tunnel-client，并做在线探测与清理。"""

    def __init__(self, build_dir: Path, subdomain: str, token: str,
                 log_dir: Path, prefix: str, *, data_conns: int = 0,
                 max_connections: int = 4096, max_streams: int = 2048):
        self.build_dir = build_dir
        self.subdomain = subdomain
        self.token = token
        self.log_dir = log_dir
        self.prefix = prefix
        self.data_conns = data_conns
        self.max_connections = max_connections
        self.max_streams = max_streams
        self.server_log = log_dir / f"{prefix}-server.log"
        self.client_log = log_dir / f"{prefix}-client.log"
        self.server: subprocess.Popen | None = None
        self.client: subprocess.Popen | None = None
        self.httpd: http.server.ThreadingHTTPServer | None = None
        self.control_port = 0
        self.public_port = 0
        self.local_port = 0
        self._server_fh = None
        self._client_fh = None

    @property
    def url(self) -> str:
        return f"http://127.0.0.1:{self.public_port}/{self.subdomain}/"

    def start(self) -> None:
        server_exe = _resolve_exe(self.build_dir, "tunnel-server")
        client_exe = _resolve_exe(self.build_dir, "tunnel-client")
        if server_exe is None or client_exe is None:
            raise RuntimeError(f"缺少 tunnel-server / tunnel-client（build_dir={self.build_dir}）")
        self.control_port, self.public_port = _free_ports(2)

        # 1) 本地 HTTP 目标（端口 0 = 内核分配）
        self.httpd = http.server.ThreadingHTTPServer(("127.0.0.1", 0), _TargetHandler)
        self.local_port = int(self.httpd.server_address[1])
        threading.Thread(target=self.httpd.serve_forever, daemon=True).start()

        env = _clean_env()
        # 2) server
        server_args = [
            str(server_exe),
            "--control-host", "127.0.0.1",
            "--public-host", "127.0.0.1",
            "--display-host", "127.0.0.1",
            "--control-port", str(self.control_port),
            "--public-port", str(self.public_port),
            "--token", self.token,
            "--max-connections", str(self.max_connections),
            "--max-streams", str(self.max_streams),
        ]
        self._server_fh = self.server_log.open("wb")
        self.server = subprocess.Popen(
            server_args, cwd=str(self.build_dir),
            stdout=self._server_fh, stderr=subprocess.STDOUT, env=env,
        )
        if not _wait_listen("127.0.0.1", self.control_port, _READY_TIMEOUT, self.server):
            raise RuntimeError(
                f"server 控制端口 {self.control_port} 未就绪（rc={self.server.poll()}）\n"
                f"server 日志尾部:\n{_tail(self.server_log)}")

        # 3) client
        client_args = [
            str(client_exe),
            "--server", f"127.0.0.1:{self.control_port}",
            "--local", f"127.0.0.1:{self.local_port}",
            "--subdomain", self.subdomain,
            "--token", self.token,
            "--max-streams", str(self.max_streams),
        ]
        if self.data_conns > 0:
            client_args += ["--data-conns", str(self.data_conns)]
        self._client_fh = self.client_log.open("wb")
        self.client = subprocess.Popen(
            client_args, cwd=str(self.build_dir),
            stdout=self._client_fh, stderr=subprocess.STDOUT, env=env,
        )

    def wait_online(self, timeout: float = _ONLINE_TIMEOUT) -> bool:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            if self.client is not None and self.client.poll() is not None:
                return False
            status, body = _http_get(self.url, timeout=2.0)
            if status == 200 and _BODY.strip() in body:
                return True
            time.sleep(0.1)
        return False

    def stop(self) -> tuple[int | None, int | None]:
        """client 先停、server 后停；返回 (server_rc, client_rc)。"""
        client_rc = _stop_proc(self.client, f"{self.prefix} client")
        server_rc = _stop_proc(self.server, f"{self.prefix} server")
        for stream in (self._client_fh, self._server_fh):
            if stream is not None:
                try:
                    stream.close()
                except OSError:
                    pass
        self._client_fh = self._server_fh = None
        if self.httpd is not None:
            self.httpd.shutdown()
            self.httpd.server_close()
            self.httpd = None
        return server_rc, client_rc


# ---------------------------------------------------------------------------
# 各步骤
# ---------------------------------------------------------------------------

@dataclass
class StepResult:
    name: str
    ok: bool
    elapsed: float
    detail: str = ""
    skipped: bool = False
    diagnosis: str = ""


def step_build(build_dir: Path, jobs: int, log_dir: Path) -> StepResult:
    started = time.monotonic()
    log_path = log_dir / "build.log"
    try:
        generator = _find_generator(build_dir)
        ninja = shutil.which("ninja")
        configure = [
            "cmake", "-S", str(_REPO), "-B", str(build_dir),
            "-DGO2CPP_WITH_TLS=ON",
            "-DGO2CPP_BUILD_TESTS=ON",
            "-DCMAKE_BUILD_TYPE=Release",
        ]
        if generator is None:
            if ninja:
                configure += ["-G", "Ninja"]
                generator = "Ninja"
            else:
                generator = "<默认>"
        elif generator == "Ninja":
            configure += ["-G", "Ninja"]

        _log(f"构建配置：{' '.join(configure)}")
        with log_path.open("wb") as stream:
            stream.write(("$ " + " ".join(configure) + "\n").encode("utf-8"))
            stream.flush()
            proc = subprocess.run(
                configure, cwd=str(_REPO), stdout=stream,
                stderr=subprocess.STDOUT, timeout=900,
            )
        if proc.returncode != 0:
            return StepResult(
                "构建", False, time.monotonic() - started,
                detail=f"configure rc={proc.returncode}",
                diagnosis=(f"cmake configure 失败（rc={proc.returncode}）。\n"
                           f"日志尾部:\n{_tail(log_path, 25)}"),
            )

        targets = ["tunnel_server", "tunnel_client",
                   "go2cpp_tunnel_test", "go2cpp_tunnel_api_test"]
        if generator == "Ninja":
            build_cmd = [ninja or "ninja", "-C", str(build_dir), *targets]
        else:
            build_cmd = ["cmake", "--build", str(build_dir),
                         "--target", *targets, "--parallel", str(jobs)]
        _log(f"构建目标：{' '.join(build_cmd)}")
        with log_path.open("ab") as stream:
            stream.write(("$ " + " ".join(build_cmd) + "\n").encode("utf-8"))
            stream.flush()
            proc = subprocess.run(
                build_cmd, cwd=str(_REPO), stdout=stream,
                stderr=subprocess.STDOUT, timeout=1800,
            )
        elapsed = time.monotonic() - started
        text = _read_text(log_path)
        errors = len(re.findall(r"(?m)^.*\berror:", text))
        warnings = len(re.findall(r"(?m)^.*\bwarning:", text))
        if proc.returncode != 0:
            return StepResult(
                "构建", False, elapsed,
                detail=f"rc={proc.returncode} errors={errors}",
                diagnosis=(f"构建失败（rc={proc.returncode}，日志中 error 行 {errors}）。\n"
                           f"日志尾部:\n{_tail(log_path, 30)}"),
            )
        return StepResult(
            "构建", True, elapsed,
            detail=f"rc=0 errors={errors} warnings={warnings} ({generator})",
        )
    except subprocess.TimeoutExpired:
        return StepResult("构建", False, time.monotonic() - started,
                          detail="超时", diagnosis=f"构建超时，日志：{log_path}")
    except Exception as exc:  # noqa: BLE001 - 单步失败不终止整轮
        return StepResult("构建", False, time.monotonic() - started,
                          detail="异常", diagnosis=f"{exc}\n构建日志：{log_path}")


_CTEST_RE = re.compile(
    r"Test\s+#\d+:\s+(\S+)\s+\.+\s*(.+)$",
    re.MULTILINE,
)


def step_ctest(build_dir: Path, timeout_override: int = 0) -> StepResult:
    started = time.monotonic()
    cmd = ["ctest", "--test-dir", str(build_dir), "-R", "tunnel",
           "--output-on-failure"]
    if timeout_override > 0:
        # 覆盖 CMake 里单测试的 TIMEOUT（tunnel 定义是 900s）：CI 中遇到挂起
        # 时快速失败，不再等 15 分钟。
        cmd += ["--timeout", str(timeout_override)]
    _log(f"ctest：{' '.join(cmd)}")
    rc, output, timed_out = _run_capture(cmd, timeout=1800, cwd=_REPO)
    elapsed = time.monotonic() - started
    if timed_out:
        return StepResult("ctest", False, elapsed, detail="超时",
                          diagnosis=(f"ctest 超时（1800s）。\n"
                                     f"输出尾部:\n{_tail_text(output, 30)}"))
    tests = [(match.group(1), match.group(2).strip())
             for match in _CTEST_RE.finditer(output)]
    passed = sum(1 for _, status in tests
                 if status.lower().startswith("passed"))
    failed = [name for name, status in tests
              if not status.lower().startswith("passed")]
    summary = re.search(r"(\d+)% tests passed, (\d+) tests failed out of (\d+)",
                        output)
    if summary:
        detail = f"{summary.group(1)}% passed, {summary.group(2)} failed, 共 {summary.group(3)}"
    else:
        detail = f"解析到 {len(tests)} 个测试"
    ok = rc == 0 and bool(tests) and not failed
    diagnosis = ""
    if not ok:
        diagnosis = (
            f"ctest rc={rc}；通过 {passed}/{len(tests)}"
            f"{'；失败: ' + ', '.join(failed) if failed else ''}。\n"
            f"输出尾部:\n{_tail_text(output, 30)}"
        )
    return StepResult("ctest -R tunnel", ok, elapsed, detail=detail,
                      diagnosis=diagnosis)


def step_smoke(build_dir: Path, log_dir: Path, *, tls: bool,
               token: str, subdomain: str) -> StepResult:
    name = "TLS 冒烟" if tls else "明文冒烟"
    started = time.monotonic()
    cmd = [
        sys.executable, str(_REPO / "tests" / "tunnel" / "run_pair.py"),
        "--build-dir", str(build_dir),
        "--token", token,
        "--subdomain", subdomain,
    ]
    if tls:
        cmd.append("--tls")
    _log(f"{name}：{' '.join(cmd)}")
    rc, output, timed_out = _run_capture(
        cmd, timeout=300, cwd=_REPO, env=_clean_env())
    elapsed = time.monotonic() - started
    if timed_out:
        return StepResult(name, False, elapsed, detail="超时",
                          diagnosis=(f"run_pair.py 超时（300s）。\n"
                                     f"输出尾部:\n{_tail_text(output, 30)}"))
    ok = rc == 0
    status_match = re.search(r"-> (\d+)\s*（", output)
    detail = f"rc=0 HTTP {status_match.group(1)}" if status_match else "rc=0"
    diagnosis = ""
    if not ok:
        diagnosis = (f"run_pair.py rc={rc}。\n"
                     f"输出尾部:\n{_tail_text(output, 30)}")
    return StepResult(name, ok, elapsed, detail=detail, diagnosis=diagnosis)


def _parse_status(payload: bytes) -> str:
    line = payload.split(b"\r\n", 1)[0]
    parts = line.split()
    if len(parts) >= 2 and parts[0].upper().startswith(b"HTTP/"):
        return parts[1].decode("ascii", errors="replace")
    return "BAD"


def _one_request(host: str, port: int, path: str,
                 barrier: threading.Barrier) -> str:
    try:
        with socket.create_connection((host, port), timeout=_CONNECT_TIMEOUT) as sock:
            sock.settimeout(_REQUEST_TIMEOUT)
            try:
                barrier.wait(timeout=60)
            except threading.BrokenBarrierError:
                return "BARRIER"
            request = (
                f"GET {path} HTTP/1.1\r\n"
                f"Host: {host}:{port}\r\n"
                "Connection: close\r\n\r\n"
            ).encode("ascii")
            sock.sendall(request)
            data = b""
            while len(data) < 4096:
                chunk = sock.recv(4096)
                if not chunk:
                    break
                data += chunk
            return _parse_status(data)
    except Exception as exc:  # noqa: BLE001 - 失败分类统计
        return f"ERR:{type(exc).__name__}"


def step_concurrency(build_dir: Path, log_dir: Path, token: str,
                     concurrency: int) -> StepResult:
    started = time.monotonic()
    subdomain = f"ci-{os.urandom(4).hex()}"
    pair = Pair(build_dir, subdomain, token, log_dir, "conc",
                max_connections=4096, max_streams=2048)
    try:
        pair.start()
        if not pair.wait_online(30.0):
            return StepResult(
                "并发 smoke", False, time.monotonic() - started,
                detail="客户端未上线",
                diagnosis=(f"并发前置：{pair.url} 未上线。\n"
                           f"server 日志尾部:\n{_tail(pair.server_log)}\n"
                           f"client 日志尾部:\n{_tail(pair.client_log)}"),
            )
        # 预热：确认路径模式 + 本地目标正常，再打并发
        status, body = _http_get(pair.url, timeout=3.0)
        if status != 200:
            return StepResult(
                "并发 smoke", False, time.monotonic() - started,
                detail=f"预热 GET -> {status}",
                diagnosis=(f"预热失败：GET {pair.url} -> {status}\n"
                           f"server 日志尾部:\n{_tail(pair.server_log)}"),
            )

        _log(f"并发 smoke：{concurrency} 条短连接（barrier 同步后同时发请求）")
        barrier = threading.Barrier(concurrency)
        futures = []
        with concurrent.futures.ThreadPoolExecutor(max_workers=concurrency) as pool:
            for _ in range(concurrency):
                futures.append(pool.submit(
                    _one_request, "127.0.0.1", pair.public_port,
                    f"/{subdomain}/", barrier))
            done, pending = concurrent.futures.wait(
                futures, timeout=_CONCURRENCY_TIMEOUT)
            statuses = []
            for future in done:
                try:
                    statuses.append(future.result())
                except Exception:  # noqa: BLE001
                    statuses.append("ERR:future")
            for _ in pending:
                statuses.append("ERR:timeout")
        counts = collections.Counter(statuses)
        ok_count = counts.get("200", 0)
        rate = ok_count / concurrency if concurrency else 0.0
        elapsed = time.monotonic() - started
        detail = (f"200={ok_count}/{concurrency} ({rate:.1%}); "
                  f"503={counts.get('503', 0)} 其他={concurrency - ok_count - counts.get('503', 0)}")
        if rate >= 0.99:
            return StepResult("并发 smoke", True, elapsed, detail=detail)
        # 失败：先停进程（日志落盘），再读尾部
        pair.stop()
        return StepResult(
            "并发 smoke", False, elapsed, detail=detail,
            diagnosis=(f"成功率 {rate:.2%} < 99%；状态分布: {dict(counts)}。\n"
                       f"server 日志尾部:\n{_tail(pair.server_log, 20)}\n"
                       f"client 日志尾部:\n{_tail(pair.client_log, 20)}"),
        )
    except Exception as exc:  # noqa: BLE001
        return StepResult("并发 smoke", False, time.monotonic() - started,
                          detail="异常",
                          diagnosis=f"{exc}\nserver 日志尾部:\n{_tail(pair.server_log)}\n"
                                    f"client 日志尾部:\n{_tail(pair.client_log)}")
    finally:
        pair.stop()


def step_gate_empty_token(build_dir: Path, log_dir: Path) -> StepResult:
    started = time.monotonic()
    server_exe = _resolve_exe(build_dir, "tunnel-server")
    if server_exe is None:
        return StepResult("安全①空 token", False, 0.0, detail="缺少 tunnel-server",
                          diagnosis=f"build_dir={build_dir} 无 tunnel-server")
    control_port, public_port = _free_ports(2)
    cmd = [
        str(server_exe), "--control-host", "127.0.0.1",
        "--public-host", "127.0.0.1",
        "--control-port", str(control_port),
        "--public-port", str(public_port),
    ]
    try:
        proc = subprocess.run(
            cmd, cwd=str(build_dir), capture_output=True, text=True,
            encoding="utf-8", errors="replace", timeout=20, env=_clean_env(),
        )
    except subprocess.TimeoutExpired:
        return StepResult("安全①空 token", False, time.monotonic() - started,
                          detail="超时（未退出）",
                          diagnosis="无 --token 启动的 server 20s 未退出，疑似未强制鉴权")
    elapsed = time.monotonic() - started
    output = (proc.stdout or "") + (proc.stderr or "")
    nonzero = proc.returncode != 0
    hint = "必须提供 --token" in output
    ok = nonzero and hint
    detail = f"rc={proc.returncode} 提示={'有' if hint else '无'}"
    diagnosis = ""
    if not ok:
        diagnosis = (f"期望非 0 退出且输出含「必须提供 --token」；"
                     f"实际 rc={proc.returncode} 提示={hint}。\n"
                     f"输出尾部:\n{_tail_text(output, 20)}")
    return StepResult("安全①空 token", ok, elapsed, detail=detail,
                      diagnosis=diagnosis)


def step_gate_duplicate(build_dir: Path, log_dir: Path, token: str) -> StepResult:
    started = time.monotonic()
    subdomain = f"ci-{os.urandom(4).hex()}"
    pair = Pair(build_dir, subdomain, token, log_dir, "dup")
    client2: subprocess.Popen | None = None
    client2_log = log_dir / "dup-client2.log"
    client2_fh = None
    try:
        pair.start()
        if not pair.wait_online(30.0):
            return StepResult(
                "安全②同名注册", False, time.monotonic() - started,
                detail="首个客户端未上线",
                diagnosis=(f"首次注册失败，无法测试二次注册。\n"
                           f"server 日志尾部:\n{_tail(pair.server_log)}"),
            )
        client_exe = _resolve_exe(build_dir, "tunnel-client")
        if client_exe is None:
            raise RuntimeError("缺少 tunnel-client")
        client2_fh = client2_log.open("wb")
        client2 = subprocess.Popen(
            [
                str(client_exe),
                "--server", f"127.0.0.1:{pair.control_port}",
                "--local", f"127.0.0.1:{pair.local_port}",
                "--subdomain", subdomain,
                "--token", token,
            ],
            cwd=str(build_dir), stdout=client2_fh,
            stderr=subprocess.STDOUT, env=_clean_env(),
        )
        rc2: int | None = None
        try:
            rc2 = client2.wait(timeout=20)
        except subprocess.TimeoutExpired:
            rc2 = None
            _stop_proc(client2, "dup client2")
        elapsed = time.monotonic() - started
        # 先停配对进程，确保 server 日志 flush 后再断言
        pair.stop()
        server_text = _read_text(pair.server_log)
        rejected = "already in use" in server_text
        ok = rejected and rc2 is not None and rc2 != 0
        detail = (f"server 拒绝={'是' if rejected else '否'} "
                  f"client2 rc={rc2}")
        diagnosis = ""
        if not ok:
            diagnosis = (
                f"期望二次注册被拒（服务端日志 'already in use'）且 client2 非 0 退出；"
                f"实际 rejected={rejected} rc2={rc2}。\n"
                f"server 日志尾部:\n{_tail(pair.server_log, 20)}\n"
                f"client2 日志尾部:\n{_tail(client2_log, 20)}")
        return StepResult("安全②同名注册", ok, elapsed, detail=detail,
                          diagnosis=diagnosis)
    except Exception as exc:  # noqa: BLE001
        return StepResult("安全②同名注册", False, time.monotonic() - started,
                          detail="异常",
                          diagnosis=(f"{exc}\nserver 日志尾部:\n{_tail(pair.server_log)}\n"
                                     f"client2 日志尾部:\n{_tail(client2_log)}"))
    finally:
        _stop_proc(client2, "dup client2")
        if client2_fh is not None:
            try:
                client2_fh.close()
            except OSError:
                pass
        pair.stop()


def _run_data_conns_attempt(build_dir: Path, log_dir: Path, token: str,
                            attempt: int) -> tuple[int, int, Path]:
    """起一次 --data-conns 2 的配对，返回 (数据连接+1 次数, 明文路径次数, server 日志)。"""
    subdomain = f"ci-{os.urandom(4).hex()}"
    pair = Pair(build_dir, subdomain, token, log_dir, f"dc{attempt}",
                data_conns=2, max_connections=4096, max_streams=2048)
    try:
        pair.start()
        if not pair.wait_online(30.0):
            return -1, -1, pair.server_log
        # 本机回环下数据连接在控制连接上线后立即建立；日志缓冲在进程
        # 退出时才 flush，因此先等 2s 再停进程、最后读文件。
        time.sleep(2.0)
    finally:
        pair.stop()
    text = _read_text(pair.server_log)
    plus = text.count("数据连接 +1")
    legacy = text.count("明文 token 兼容路径")
    return plus, legacy, pair.server_log


def step_gate_data_conns(build_dir: Path, log_dir: Path, token: str) -> StepResult:
    started = time.monotonic()
    last_plus, last_legacy, last_log = -1, -1, None
    for attempt in (1, 2):
        try:
            plus, legacy, log_path = _run_data_conns_attempt(
                build_dir, log_dir, token, attempt)
        except Exception as exc:  # noqa: BLE001
            return StepResult("安全③data-conns", False,
                              time.monotonic() - started, detail="异常",
                              diagnosis=str(exc))
        last_plus, last_legacy, last_log = plus, legacy, log_path
        if plus >= 2:
            break
    elapsed = time.monotonic() - started
    if last_plus < 2:
        return StepResult(
            "安全③data-conns", False, elapsed,
            detail=f"数据连接建立数={max(last_plus, 0)}",
            diagnosis=(f"--data-conns 2 后服务端日志「数据连接 +1」={last_plus}（期望 ≥2），"
                       f"门禁无效。\nserver 日志尾部:\n{_tail(last_log, 20)}"),
        )
    legacy_count = max(last_legacy, 0)
    ok = legacy_count == 0
    detail = f"数据连接+1={last_plus} 明文兼容路径={legacy_count}"
    diagnosis = ""
    if not ok:
        diagnosis = (
            f"期望「明文 token 兼容路径」=0，实际 {legacy_count} 次"
            f"（客户端应回传 session-id）。\n"
            f"server 日志尾部:\n{_tail(last_log, 25)}")
    return StepResult("安全③data-conns", ok, elapsed, detail=detail,
                      diagnosis=diagnosis)


# ---------------------------------------------------------------------------
# 汇总与入口
# ---------------------------------------------------------------------------

def _print_table(results: list[StepResult], total_elapsed: float,
                 build_dir: Path) -> None:
    pass_count = sum(1 for r in results if r.ok and not r.skipped)
    fail_count = sum(1 for r in results if not r.ok)
    skip_count = sum(1 for r in results if r.skipped)
    print("=" * 78)
    print(f" tunnel 一键回归汇总（HEAD {_git_head().split(' ', 1)[0]}）")
    print(f" 构建目录：{build_dir}")
    print("=" * 78)
    for index, result in enumerate(results, 1):
        status = "SKIP" if result.skipped else ("PASS" if result.ok else "FAIL")
        print(f" {index:>2}. {result.name:<18} {status:<4} "
              f"{result.elapsed:>7.1f}s  {result.detail}")
    print("-" * 78)
    print(f" 统计：PASS {pass_count} / FAIL {fail_count} / SKIP {skip_count}"
          f"    总耗时 {total_elapsed:.1f}s")
    print("=" * 78)
    failures = [r for r in results if not r.ok]
    if failures:
        print("\n失败诊断：")
        for result in failures:
            print(f"\n[FAIL] {result.name}（{result.elapsed:.1f}s）")
            for line in (result.diagnosis or result.detail).splitlines():
                print(f"  {line}")
        print()


def _finish(results: list[StepResult], started: float, build_dir: Path,
            log_dir: Path, keep_logs: bool) -> int:
    """打印汇总表、按需保留日志，返回 0/1。"""
    total = time.monotonic() - started
    _print_table(results, total, build_dir)
    failed = [r for r in results if not r.ok]
    if keep_logs or failed:
        _log(f"日志目录保留：{log_dir}")
    else:
        shutil.rmtree(log_dir, ignore_errors=True)
    return 0 if not failed else 1


def _run(args: argparse.Namespace) -> int:
    if os.name == "nt":
        print("=" * 78)
        print(" Windows 侧不支持本脚本的 TLS/并发/安全门禁（按 Linux 语义编写）。")
        print(" 请在 Windows 用 run_pair.py 执行端到端冒烟：")
        print("   python tests\\tunnel\\run_pair.py --build-dir <Windows 构建目录>")
        print("   # 需先用 MinGW/MSVC 构建 tunnel-server / tunnel-client；--tls 仅 Linux。")
        print(" 完整一键回归（构建/ctest/1000 并发/门禁）请在 WSL/Linux 侧执行：")
        print("   python3 scripts/tunnel_ci.py")
        print(" 详见 docs/modules/tunnel.md「一键回归」小节。")
        print("=" * 78)
        return 2
    for tool in ("cmake", "ctest"):
        if shutil.which(tool) is None:
            _log(f"FAIL 缺少 {tool}（PATH 中未找到）")
            return 2

    repo = _REPO
    if not (repo / "src" / "tunnel").is_dir():
        _log(f"FAIL 当前脚本不在 Go2Cpp 真树（{repo} 无 src/tunnel），"
             f"真树是 /UserData/CodexWorkSpace/Go2cpp")
        return 2

    build_dir = Path(args.build_dir).expanduser()
    if not build_dir.is_absolute():
        build_dir = repo / build_dir
    build_dir = build_dir.resolve()
    jobs = args.jobs if args.jobs > 0 else (os.cpu_count() or 4)
    token = os.urandom(12).hex()
    log_dir = Path(tempfile.mkdtemp(prefix="tunnel-ci-"))
    started = time.monotonic()
    results: list[StepResult] = []
    _log(f"真树：{repo}")
    _log(f"HEAD：{_git_head()}")
    _log(f"日志：{log_dir}")

    def record(result: StepResult) -> None:
        results.append(result)
        status = "SKIP" if result.skipped else ("PASS" if result.ok else "FAIL")
        suffix = f"（{result.detail}）" if result.detail else ""
        print(f"[tunnel-ci] {status} {result.name} {result.elapsed:.1f}s{suffix}",
              flush=True)

    try:
        build_result = step_build(build_dir, jobs, log_dir)
        record(build_result)
        if not build_result.ok:
            return _finish(results, started, build_dir, log_dir, args.keep_logs)
        server_exe = _resolve_exe(build_dir, "tunnel-server")
        client_exe = _resolve_exe(build_dir, "tunnel-client")
        if server_exe is None or client_exe is None:
            results.append(StepResult(
                "后续步骤", False, 0.0, detail="构建产物缺失",
                diagnosis=f"构建目录 {build_dir} 缺 tunnel-server / tunnel-client，"
                          f"后续冒烟/并发/门禁无法执行。"))
            return _finish(results, started, build_dir, log_dir, args.keep_logs)

        record(step_ctest(build_dir, args.ctest_timeout))
        record(step_smoke(build_dir, log_dir, tls=False, token=token,
                          subdomain=f"ci-{os.urandom(3).hex()}"))
        record(step_smoke(build_dir, log_dir, tls=True, token=token,
                          subdomain=f"ci-{os.urandom(3).hex()}"))

        if args.quick:
            record(StepResult("并发 smoke", True, 0.0,
                              detail="--quick 跳过", skipped=True))
        else:
            record(step_concurrency(build_dir, log_dir, token,
                                    args.concurrency))

        record(step_gate_empty_token(build_dir, log_dir))
        record(step_gate_duplicate(build_dir, log_dir, token))
        record(step_gate_data_conns(build_dir, log_dir, token))
    except KeyboardInterrupt:
        _log("收到 Ctrl-C，清理后退出")
        _log(f"日志目录保留：{log_dir}")
        return 130

    return _finish(results, started, build_dir, log_dir, args.keep_logs)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="tunnel_ci.py",
        description="tunnel 一键回归：构建 → ctest → 明文/TLS 冒烟 → 1000 并发 → 安全门禁。",
        epilog="示例: python3 scripts/tunnel_ci.py --quick",
    )
    parser.add_argument("--build-dir", default=_BUILD_NAME,
                        help=f"构建目录（默认 {_BUILD_NAME}）")
    parser.add_argument("--quick", action="store_true",
                        help="跳过 1000 并发 smoke")
    parser.add_argument("--concurrency", type=int, default=1000,
                        help="并发短连接数（默认 1000）")
    parser.add_argument("--jobs", type=int, default=0,
                        help="并行编译数（默认 CPU 核数）")
    parser.add_argument("--ctest-timeout", type=int, default=0,
                        help="覆盖单个 ctest 用例超时秒数（默认 0=沿用 CMake TIMEOUT）")
    parser.add_argument("--keep-logs", action="store_true",
                        help="成功时也保留临时日志目录")
    args = parser.parse_args(argv)
    if args.concurrency < 10:
        _log("FAIL --concurrency 至少为 10")
        return 2
    try:
        return _run(args)
    except Exception as exc:  # noqa: BLE001 - 顶层兜底：打印诊断并返回 1
        import traceback
        traceback.print_exc()
        _log(f"FAIL 未捕获异常: {exc}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
