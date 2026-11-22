#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""tunnel 真实服务集成示例：本地 C++ HTTP 服务 -> tunnel -> 公网 URL。

一条命令完成：
  1. 编译并启动 user/modules/tunnel/example/http_server.cpp（go2cpp::http）；
  2. 起 tunnel-server（强制 token，可选 TLS）；
  3. 起 tunnel-client，把本地端口发布为 /<subdomain>/；
  4. 打印公网 URL，用 curl 验证 /health、/hello、POST /echo；
  5. 退出时按 client -> server -> 本地服务的顺序清理。

复用 tests/tunnel/run_pair.py 的 launcher 逻辑（构建目录发现、空闲端口、
TLS 自签证书、TLS 握手/明文拒绝探针、进程清理），不复制隧道实现。

用法（仓库根执行）：
  python3 user/modules/tunnel/example/run_example.py
  python3 user/modules/tunnel/example/run_example.py --tls
  python3 user/modules/tunnel/example/run_example.py --build-dir .build-p204
  python3 user/modules/tunnel/example/run_example.py --server-bin /path/to/http_server

退出码：0 = 通过；1 = 运行失败；2 = 参数/环境/构建失败。
"""

from __future__ import annotations

import argparse
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

_REPO = Path(__file__).resolve().parents[4]
_SOURCE = Path(__file__).resolve().with_name("http_server.cpp")
_RUN_PAIR = _REPO / "tests" / "tunnel" / "run_pair.py"
_EXAMPLE_PREFIX = "[tunnel-example]"

# 示例服务链接的 go2cpp_network 及其直接依赖（与 CMake 测试目标的链接顺序一致）。
_NETWORK_LIBS = (
    "go2cpp_network",
    "go2cpp_sync",
    "go2cpp_net_addr",
    "go2cpp_io",
    "go2cpp_context",
    "go2cpp_error",
    "go2cpp_scheduler",
    "go2cpp_fiber",
    "go2cpp_platform",
    "go2cpp_log",
)


class ExampleError(RuntimeError):
    """带退出码的失败；由 main() 统一打印与返回。"""

    def __init__(self, message: str, code: int = 1) -> None:
        super().__init__(message)
        self.code = code


def _log(message: str) -> None:
    print(f"{_EXAMPLE_PREFIX} {message}", flush=True)


def _load_run_pair():
    """按文件路径加载 tests/tunnel/run_pair.py，复用其 launcher 辅助函数。"""
    if not _RUN_PAIR.is_file():
        raise ExampleError(f"缺少 {_RUN_PAIR}（请在仓库根执行）", 2)
    spec = importlib.util.spec_from_file_location("go2cpp_tunnel_run_pair", _RUN_PAIR)
    module = importlib.util.module_from_spec(spec)
    assert spec.loader is not None
    spec.loader.exec_module(module)
    return module


def _find_lib(build_dir: Path, name: str) -> Path | None:
    """在构建目录里找库文件（优先未版本化 .so 符号链接）。"""
    patterns = (f"lib{name}.so", f"lib{name}.so.*", f"lib{name}.dylib",
                f"lib{name}.a")
    for pattern in patterns:
        matches = sorted(build_dir.glob(pattern))
        if matches:
            return matches[0]
    return None


def _discover_build_dir(run_pair, explicit: str | None) -> Path:
    """找同时含 tunnel 两端与 network 库的构建目录；显式目录只做存在性校验。"""
    candidates = [Path(explicit).expanduser().resolve()] if explicit \
        else list(run_pair._build_candidates())
    for candidate in candidates:
        if not candidate.is_dir():
            continue
        if (run_pair._find_exe(candidate, "tunnel-server") is None
                or run_pair._find_exe(candidate, "tunnel-client") is None):
            continue
        if explicit:
            return candidate
        if _find_lib(candidate, "go2cpp_network") is not None:
            return candidate
    if explicit:
        raise ExampleError(
            f"构建目录 {explicit} 缺少 tunnel-server / tunnel-client", 2)
    raise ExampleError(
        "没找到同时含 tunnel-server/tunnel-client 与 libgo2cpp_network 的构建目录；\n"
        "先构建：cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON\n"
        "         cmake --build build --target tunnel-server tunnel-client -j\n"
        "或指定：--build-dir <目录> / --server-bin <预编译示例服务>", 2)


def _build_example(run_pair, build_dir: Path, out_dir: Path) -> Path:
    """用系统 C++ 编译器把示例服务链接到构建目录里的 go2cpp_network。"""
    compiler = os.environ.get("CXX") or shutil.which("c++") or shutil.which("g++")
    if not compiler:
        raise ExampleError("找不到 C++ 编译器（设置 CXX 或安装 g++）", 2)
    libs: list[Path] = []
    for name in _NETWORK_LIBS:
        lib = _find_lib(build_dir, name)
        if lib is None:
            raise ExampleError(
                f"构建目录 {build_dir} 缺少 lib{name}；"
                "该目录需包含 network 模块（不要把 tunnel-only 构建目录传进来）", 2)
        libs.append(lib)
    output = out_dir / "tunnel-example-http"
    command = [
        compiler, "-std=c++17", "-O2", "-g", "-pthread",
        "-I", str(_REPO / "include"), str(_SOURCE), "-o", str(output),
        "-Wl,-rpath," + str(build_dir), *[str(lib) for lib in libs],
    ]
    _log(f"编译示例服务: {_SOURCE.name} -> {output}")
    proc = subprocess.run(command, capture_output=True, timeout=180)
    build_log = out_dir / "example-build.log"
    build_log.write_bytes(proc.stdout + proc.stderr)
    if proc.returncode != 0:
        detail = (proc.stderr or proc.stdout).decode("utf-8", errors="replace")
        raise ExampleError(
            f"示例服务编译失败（rc={proc.returncode}）：\n{detail[-2000:]}", 2)
    return output


def _start(cmd: list[str], log_path: Path, env: dict[str, str],
           cwd: str | None):
    """启动子进程，stdout/stderr 落到独立日志；返回 (proc, 文件句柄)。"""
    handle = log_path.open("wb")
    try:
        proc = subprocess.Popen(cmd, cwd=cwd, stdout=handle,
                                stderr=subprocess.STDOUT, env=env)
    except OSError:
        handle.close()
        raise
    return proc, handle


def _tail(path: Path, lines: int = 12) -> str:
    try:
        rows = path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return "<无日志>"
    return "\n".join(rows[-lines:]) if rows else "<空日志>"


def _request(run_pair, url: str, method: str = "GET",
             body: bytes | None = None,
             timeout: float = 3.0) -> tuple[int | None, bytes, str]:
    """发一次 HTTP 请求；优先 curl（满足示例的 curl 验证要求），否则 urllib。"""
    curl = run_pair._find_curl()
    if curl:
        command = [curl, "-sS", "--max-time", f"{timeout:g}", "-X", method]
        if body is not None:
            command += ["-H", "Content-Type: text/plain", "--data-binary",
                        body.decode("utf-8", errors="replace")]
        command += ["-w", "\n%{http_code}", url]
        try:
            proc = subprocess.run(command, capture_output=True, timeout=timeout + 2)
            if proc.returncode == 0:
                split = proc.stdout.rfind(b"\n")
                if split >= 0:
                    try:
                        return int(proc.stdout[split + 1:].strip()), \
                            proc.stdout[:split], "curl"
                    except ValueError:
                        pass
        except (OSError, subprocess.TimeoutExpired):
            pass
    request = urllib.request.Request(url, data=body, method=method)
    if body is not None:
        request.add_header("Content-Type", "text/plain")
    try:
        with urllib.request.urlopen(request, timeout=timeout) as response:
            return response.status, response.read(512), "urllib"
    except urllib.error.HTTPError as exc:
        return exc.code, exc.read(512), "urllib"
    except Exception:  # noqa: BLE001 - 轮询阶段连接失败属正常
        return None, b"", "urllib"


def _expect(run_pair, url: str, method: str, expected_status: int,
            needle: bytes, *, body: bytes | None = None,
            timeout: float = 5.0) -> tuple[int, bytes, str]:
    status, payload, tool = _request(run_pair, url, method, body, timeout)
    label = f"{method} {url}"
    if status != expected_status or needle not in payload:
        raise ExampleError(
            f"{label} -> {status}，期望 {expected_status} 且包含 {needle!r}；"
            f"实际 body={payload[:200]!r}（{tool}）")
    _log(f"verify       : {label} -> {status}（{tool}）")
    return status, payload, tool


def _wait_health(run_pair, url: str, client: subprocess.Popen,
                 timeout: float) -> float:
    """等公网 /health 可访问；client 提前退出立即失败。"""
    started = time.monotonic()
    deadline = started + timeout
    status: int | None = None
    payload = b""
    tool = "?"
    while time.monotonic() < deadline:
        if client.poll() is not None:
            raise ExampleError(f"tunnel-client 提前退出（rc={client.poll()}）")
        status, payload, tool = _request(run_pair, url, timeout=2.0)
        if status == 200 and b'"status":"ok"' in payload:
            return time.monotonic() - started
        time.sleep(0.1)
    raise ExampleError(
        f"公网 URL 在 {timeout:g}s 内未上线：{url} -> {status} "
        f"body={payload[:160]!r}（{tool}）")


def _stop(proc: subprocess.Popen | None, handle, name: str) -> int | None:
    """终止进程并关闭日志句柄；返回 rc。"""
    code = None
    if proc is not None:
        if proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                try:
                    proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    _log(f"warn: {name} 无法终止")
        code = proc.returncode
    if handle is not None:
        try:
            handle.close()
        except OSError:
            pass
    return code


def _print_summary(public_url: str, local_port: int, tls: bool,
                   elapsed: float) -> None:
    print("=" * 72)
    print(f" PASS  tunnel 集成示例成功（{elapsed:.2f}s）")
    print(f"   公网 URL : {public_url}")
    print(f"   本地服务 : http://127.0.0.1:{local_port}/（go2cpp::http）")
    print("   已验证   : GET /health | GET /hello | POST /echo")
    print(f"   TLS      : {'已启用（control/data；public 仍为明文 HTTP）' if tls else '未启用（仅本机回环）'}")
    print("-" * 72)
    print(" 手动复验：")
    print(f"   curl -sS {public_url}health")
    print(f"   curl -sS {public_url}hello")
    print(f"   curl -sS -X POST --data-binary 'tunnel-example-echo' {public_url}echo")
    print(" 等价启动：tests/tunnel/run_pair.py --local <本地端口>"
          + (" --tls" if tls else ""))
    print("=" * 72)


def _run(args: argparse.Namespace) -> int:
    run_pair = _load_run_pair()
    started = time.monotonic()
    log_dir = Path(tempfile.mkdtemp(prefix="tunnel-example-"))
    server_log = log_dir / "server.log"
    client_log = log_dir / "client.log"
    example_log = log_dir / "example-http.log"
    server = client = example = None
    server_fh = client_fh = example_fh = None
    success = False
    try:
        build_dir = _discover_build_dir(run_pair, args.build_dir)
        server_exe = run_pair._find_exe(build_dir, "tunnel-server")
        client_exe = run_pair._find_exe(build_dir, "tunnel-client")
        if server_exe is None or client_exe is None:
            raise ExampleError(f"{build_dir} 缺少 tunnel-server / tunnel-client", 2)
        _log(f"构建目录 : {build_dir}")
        _log(f"二进制   : {server_exe.name} + {client_exe.name}")

        example_bin = Path(args.server_bin).expanduser().resolve() if args.server_bin \
            else _build_example(run_pair, build_dir, log_dir)
        if not example_bin.is_file():
            raise ExampleError(f"示例服务不存在: {example_bin}", 2)

        # 1) 本地 C++ 服务（端口由 Python 选，避免解析子进程输出）
        local_port = run_pair._free_port()
        env = dict(os.environ)
        env["PATH"] = os.pathsep.join(
            run_pair._path_prefix(args, server_exe) + [env.get("PATH", "")])
        example, example_fh = _start(
            [str(example_bin), "--host", "127.0.0.1", "--port", str(local_port)],
            example_log, env, run_pair._cwd_for(example_bin))
        _log(f"本地服务 : http://127.0.0.1:{local_port}/（启动中）")
        if not run_pair._wait_tcp("127.0.0.1", local_port, 10.0):
            raise ExampleError(
                f"本地服务未就绪（rc={example.poll()}）\n{_tail(example_log)}")
        base_local = f"http://127.0.0.1:{local_port}"
        _expect(run_pair, base_local + "/health", "GET", 200, b'"status":"ok"')
        _expect(run_pair, base_local + "/hello", "GET", 200,
                b"hello from go2cpp::http via tunnel")
        _expect(run_pair, base_local + "/echo", "POST", 200,
                b"tunnel-example-echo", body=b"tunnel-example-echo")

        # 2) tunnel-server（强制 token；TLS 环境变量与 run_pair.py 一致）
        control_port = args.control_port or run_pair._free_port()
        public_port = args.public_port or run_pair._free_port()
        token = args.token or os.urandom(8).hex()
        subdomain = args.subdomain or f"example-{os.urandom(3).hex()}"
        public_url = f"http://127.0.0.1:{public_port}/{subdomain}/"
        _log(f"端口     : control={control_port} public={public_port} "
             f"local={local_port}")
        _log(f"子域名   : {subdomain}（token 已隐藏）")

        server_env = dict(env)
        client_env = dict(env)
        tls_cert: Path | None = None
        tls_openssl: str | None = None
        if args.tls:
            tls_openssl = run_pair._find_openssl()
            if tls_openssl is None:
                raise ExampleError("--tls 需要 openssl 命令（生成自签证书）", 2)
            try:
                tls_cert, tls_key = run_pair._generate_self_signed_cert(log_dir)
            except RuntimeError as exc:
                raise ExampleError(str(exc), 2) from exc
            server_env.update({
                "GO2CPP_TUNNEL_TLS": "1",
                "GO2CPP_TUNNEL_TLS_CERT": str(tls_cert),
                "GO2CPP_TUNNEL_TLS_KEY": str(tls_key),
                "GO2CPP_TUNNEL_TLS_PORTS": str(control_port),
            })
            client_env.update({
                "GO2CPP_TUNNEL_TLS": "1",
                "GO2CPP_TUNNEL_TLS_SERVER": f"127.0.0.1:{control_port}",
                "GO2CPP_TUNNEL_TLS_CA": str(tls_cert),
                "GO2CPP_TUNNEL_TLS_SERVER_NAME": "127.0.0.1",
            })
            _log(f"TLS      : 自签证书 {tls_cert.name}（CN/SAN=127.0.0.1）")

        server, server_fh = _start(
            [str(server_exe), "--control-host", "127.0.0.1",
             "--public-host", "127.0.0.1", "--display-host", "127.0.0.1",
             "--control-port", str(control_port),
             "--public-port", str(public_port), "--token", token],
            server_log, server_env, run_pair._cwd_for(server_exe))
        _log(f"server   : control {control_port} / public {public_port}（启动中）")
        if not run_pair._wait_listen(control_port, args.server_ready_timeout, server):
            raise ExampleError(
                f"server 控制端口 {control_port} 未就绪（rc={server.poll()}）\n"
                f"{_tail(server_log)}")

        if args.tls:
            assert tls_openssl is not None and tls_cert is not None
            subject = run_pair._tls_certificate_subject(
                tls_openssl, control_port, tls_cert)
            if not subject:
                raise ExampleError("openssl s_client 未能验证 control 端口证书")
            rejected, detail = run_pair._tls_plaintext_rejected(control_port)
            if not rejected:
                raise ExampleError(f"control 端口未拒绝明文连接：{detail}")
            _log(f"TLS 校验 : {subject}")
            _log(f"TLS 明文 : 已拒绝（{detail}）")

        # 3) tunnel-client 发布本地端口
        client, client_fh = _start(
            [str(client_exe), "--server", f"127.0.0.1:{control_port}",
             "--local", f"127.0.0.1:{local_port}",
             "--subdomain", subdomain, "--token", token],
            client_log, client_env, run_pair._cwd_for(client_exe))
        _log(f"client   : --local 127.0.0.1:{local_port} "
             f"--subdomain {subdomain}")
        _log(f"公网 URL : {public_url}")

        # 4) 公网验证
        online = _wait_health(run_pair, public_url + "health", client,
                              args.client_timeout)
        _log(f"online   : GET {public_url}health（{online:.2f}s）")
        _expect(run_pair, public_url + "health", "GET", 200, b'"status":"ok"')
        _expect(run_pair, public_url + "hello", "GET", 200,
                b"hello from go2cpp::http via tunnel")
        _expect(run_pair, public_url + "echo", "POST", 200,
                b"tunnel-example-echo", body=b"tunnel-example-echo")

        _print_summary(public_url, local_port, args.tls,
                       time.monotonic() - started)
        success = True
        return 0
    finally:
        client_rc = _stop(client, client_fh, "client")
        server_rc = _stop(server, server_fh, "server")
        example_rc = _stop(example, example_fh, "example")
        _log(f"cleanup  : client={client_rc} server={server_rc} example={example_rc}"
             "（由 launcher 终止）")
        if success:
            if args.keep_logs:
                _log(f"日志目录 : {log_dir}")
            else:
                shutil.rmtree(log_dir, ignore_errors=True)
        else:
            _log(f"FAIL 日志保留: {log_dir}")
            _log(f"server 日志尾部:\n{_tail(server_log)}")
            _log(f"client 日志尾部:\n{_tail(client_log)}")
            _log(f"example 日志尾部:\n{_tail(example_log)}")


def _parse_args(argv: list[str] | None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        prog="run_example.py",
        description="本地 C++ HTTP 服务 -> tunnel -> 公网 URL 的一条命令示例",
        epilog="示例: python3 user/modules/tunnel/example/run_example.py --tls")
    parser.add_argument("--build-dir", default=os.environ.get("GO2CPP_BUILD_DIR"),
                        help="含 tunnel-server/client 与 libgo2cpp_network 的构建目录")
    parser.add_argument("--server-bin", default=None,
                        help="预编译的示例 HTTP 服务；缺省用 C++ 现场编译")
    parser.add_argument("--token", default=None, help="两端共享 token（缺省随机）")
    parser.add_argument("--subdomain", default=None,
                        help="子域名（缺省 example-<随机>）")
    parser.add_argument("--control-port", type=int, default=0, help="0 = 自动选")
    parser.add_argument("--public-port", type=int, default=0, help="0 = 自动选")
    parser.add_argument("--tls", action="store_true",
                        help="control/data 连接启用 TLS（自签证书；Linux/WSL）")
    parser.add_argument("--server-ready-timeout", type=float, default=5.0,
                        help="server 控制端口就绪上限（秒）")
    parser.add_argument("--client-timeout", type=float, default=30.0,
                        help="公网 URL 上线等待上限（秒）")
    parser.add_argument("--mingw-bin", default=None,
                        help="Windows DLL 目录（Linux 忽略）")
    parser.add_argument("--keep-logs", action="store_true", help="保留日志目录")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = _parse_args(argv)
    if os.name == "nt":
        print("[tunnel-example] Windows 侧 TLS fail-closed；请使用已构建的两端运行：")
        print("  python tests\\tunnel\\run_pair.py --build-dir <Windows 构建目录> --local <端口>")
        print("  本脚本的示例服务现场编译只支持 Linux/WSL。")
        return 2
    try:
        return _run(args)
    except ExampleError as exc:
        _log(f"FAIL {exc}")
        return exc.code
    except KeyboardInterrupt:
        _log("收到 Ctrl-C，已清理")
        return 130


if __name__ == "__main__":
    sys.exit(main())
