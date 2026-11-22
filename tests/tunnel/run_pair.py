#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""一条命令跑通 tunnel：自动选端口、起 server + client、起本地目标、验证公网 URL、清理。

隧道两端是「前台服务端 + 连入客户端」，单独直跑必然失败（client 连不上、
server 等不到注册）。本脚本按顺序配对拉起并做端到端验证：

  1. 自动发现构建目录（也可 --build-dir 指定），校验 tunnel-server / tunnel-client；
  2. 自动选 3 个空闲端口（control / public / local）；
  3. 起本地 HTTP 目标（缺省为脚本内置演示服务，--local 可换成你正在跑的服务）；
  4. 先起 tunnel-server，TCP 探测控制端口就绪（默认最多 5s）；
  5. 再起 tunnel-client 连入；
  6. 用 curl（缺失时回退 urllib）轮询公网 URL，缺省要求 200 + 固定 body；
  7. 内置目标额外验证 404 透传，最后统一清理进程与临时日志。

用法（在仓库根执行，全部参数可省略）：

  python3 tests/tunnel/run_pair.py                    # Linux / WSL：一条命令
  python  tests/tunnel/run_pair.py                    # Windows（MinGW）：一条命令
  python3 tests/tunnel/run_pair.py --local 8080       # 发布你正在跑的服务
  python3 tests/tunnel/run_pair.py --build-dir .build-p204
  python  tests/tunnel/run_pair.py --mingw-bin "D:\\mingw64-13\\mingw64\\bin"

退出码：0 = 通过；1 = 失败；2 = 参数或二进制缺失。
"""

from __future__ import annotations

import argparse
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
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

_IS_WINDOWS = os.name == "nt"
_BODY = b"tunnel-pair-ok\n"
_DEFAULT_MINGW_BIN = r"D:\mingw64-13\mingw64\bin"
_DEFAULT_SERVER_TIMEOUT = 5.0
_DEFAULT_CLIENT_TIMEOUT = 60.0
_REPO_ROOT = Path(__file__).resolve().parents[2]


def _is_wsl() -> bool:
    """Linux 且运行在 WSL 下（可以执行 .exe，PATH 会被 interop 转成 Windows PATH）。"""
    if _IS_WINDOWS:
        return False
    try:
        return "microsoft" in Path("/proc/version").read_text(
            encoding="utf-8", errors="replace").lower()
    except OSError:
        return False


_WSL = _is_wsl()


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
    print(f"[tunnel-pair] {message}", flush=True)


def _step(index: int, total: int, message: str) -> None:
    print(f"[tunnel-pair] 步骤 {index}/{total}  {message}", flush=True)


def _free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _exe_suffixes() -> tuple[str, ...]:
    if _IS_WINDOWS:
        return (".exe",)
    if _WSL:
        return ("", ".exe")
    return ("",)


def _find_exe(build_dir: Path | None, name: str) -> Path | None:
    """在构建目录（含 MSVC 的 Release/Debug 子目录）里找可执行文件。"""
    if build_dir is None or not build_dir.is_dir():
        return None
    suffixes = _exe_suffixes()
    for suffix in suffixes:
        candidate = build_dir / f"{name}{suffix}"
        if candidate.is_file() and os.access(candidate, os.X_OK):
            return candidate
    # MSVC 多配置生成器：Release/ 或 Debug/ 子目录
    try:
        children = sorted(build_dir.iterdir())
    except OSError:
        return None
    for sub in children:
        if not sub.is_dir():
            continue
        for suffix in suffixes:
            candidate = sub / f"{name}{suffix}"
            if candidate.is_file() and os.access(candidate, os.X_OK):
                return candidate
    return None


def _build_candidates() -> list[Path]:
    """按优先级列出可能的构建目录：先标准 build/，再已知历史目录，最后按时间倒序。"""
    candidates: list[Path] = []
    env_dir = os.environ.get("GO2CPP_BUILD_DIR")
    if env_dir:
        candidates.append(Path(env_dir))
    for name in ("build", "build-release", "out/build/Release", "out/build"):
        candidates.append(_REPO_ROOT / name)
    known = (".build-p2-mingw", ".build-p204", ".build-t3-tunnel") if _IS_WINDOWS \
        else (".build-p204", ".build-t3-tunnel", ".build-p2-mingw")
    for name in known:
        candidates.append(_REPO_ROOT / name)
    try:
        historical = sorted(
            (p for p in _REPO_ROOT.glob(".build-*") if p.is_dir()),
            key=lambda p: p.stat().st_mtime,
            reverse=True,
        )
        candidates.extend(historical)
    except OSError:
        pass
    return candidates


def _discover_build_dir() -> tuple[Path | None, list[Path]]:
    """自动发现同时含 tunnel-server 与 tunnel-client 的构建目录。"""
    tried: list[Path] = []
    seen: set[str] = set()
    for candidate in _build_candidates():
        try:
            key = str(candidate.resolve())
        except OSError:
            key = str(candidate)
        if key in seen or not candidate.is_dir():
            continue
        seen.add(key)
        tried.append(candidate)
        if _find_exe(candidate, "tunnel-server") and _find_exe(candidate, "tunnel-client"):
            return candidate, tried
    return None, tried


def _normalize_bin_dir(value: str) -> Path:
    """把 Windows 路径（WSL 下）转成 /mnt/<drive>/...；其它原样返回。"""
    if _WSL and re.match(r"^[A-Za-z]:[\\/]", value):
        drive = value[0].lower()
        rest = value[2:].replace("\\", "/")
        return Path(f"/mnt/{drive}{rest}")
    return Path(value)


def _path_prefix(args: argparse.Namespace, server_exe: Path) -> list[str]:
    """构造子进程 PATH 前缀：MinGW DLL 目录 + 二进制所在目录。"""
    parts: list[str] = []
    if args.mingw_bin:
        parts.append(str(_normalize_bin_dir(args.mingw_bin)))
    default_mingw = Path(_DEFAULT_MINGW_BIN) if _IS_WINDOWS else Path("/mnt/d/mingw64-13/mingw64/bin")
    if default_mingw.is_dir():
        parts.append(str(default_mingw))
    parts.append(str(server_exe.parent))
    return parts


def _cwd_for(exe: Path) -> str | None:
    """子进程工作目录；UNC 路径（Windows 无法作为 cwd）回退到临时目录。"""
    if _IS_WINDOWS and str(exe).startswith("\\\\"):
        return tempfile.gettempdir()
    return str(exe.parent)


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


def _wait_tcp(host: str, port: int, timeout: float) -> bool:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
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


def _find_openssl() -> str | None:
    """返回 openssl 可执行文件；--tls 生成自签证书与 s_client 验证都要用。"""
    for name in ("openssl", "openssl.exe"):
        found = shutil.which(name)
        if found:
            return found
    return None


def _generate_self_signed_cert(directory: Path) -> tuple[Path, Path]:
    """生成 CN/SAN 都是 127.0.0.1 的自签证书（1 天有效，仅测试用）。"""
    openssl = _find_openssl()
    if openssl is None:
        raise RuntimeError("--tls 需要 openssl 命令（生成自签证书）")
    cert = directory / "tls-cert.pem"
    key = directory / "tls-key.pem"
    try:
        proc = subprocess.run(
            [
                openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes",
                "-keyout", str(key), "-out", str(cert), "-days", "1",
                "-subj", "/CN=127.0.0.1",
                "-addext", "subjectAltName=IP:127.0.0.1,DNS:localhost",
                "-addext", "basicConstraints=critical,CA:TRUE",
            ],
            capture_output=True,
            timeout=60,
        )
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise RuntimeError(f"生成自签证书失败: {exc}") from exc
    if proc.returncode != 0 or not cert.is_file() or not key.is_file():
        detail = (proc.stderr or proc.stdout).decode("utf-8", errors="replace").strip()
        raise RuntimeError(f"生成自签证书失败: {detail[:200]}")
    return cert, key


def _tls_certificate_subject(openssl: str, port: int, cafile: Path) -> str:
    """openssl s_client 校验 control 端口证书链，返回 subject 行（失败返回空串）。"""
    try:
        proc = subprocess.run(
            [
                openssl, "s_client", "-connect", f"127.0.0.1:{port}",
                "-servername", "127.0.0.1", "-verify_ip", "127.0.0.1",
                "-CAfile", str(cafile), "-verify_return_error", "-brief",
            ],
            input=b"",
            capture_output=True,
            timeout=15,
        )
    except (OSError, subprocess.TimeoutExpired):
        return ""
    if proc.returncode != 0:
        return ""
    output = (proc.stdout + proc.stderr).decode("utf-8", errors="replace")
    for line in output.splitlines():
        stripped = line.strip()
        if (stripped.startswith("subject=") or stripped.startswith("Subject:")
                or stripped.startswith("Peer certificate:")):
            return stripped
    return ""


def _tls_plaintext_rejected(port: int) -> tuple[bool, str]:
    """明文 TCP 探 control 端口：TLS 服务端应回 alert 或直接断开，而不是 16B challenge。"""
    try:
        with socket.create_connection(("127.0.0.1", port), timeout=2.0) as sock:
            # 16 字节伪帧：明文服务端会把它当成未知帧并回 challenge。
            sock.sendall(b"G2CT" + b"\x00" * 12)
            sock.settimeout(2.0)
            try:
                data = sock.recv(64)
            except socket.timeout:
                return False, "明文连接未被拒绝（2s 无响应）"
    except OSError as exc:
        return True, f"连接被拒绝（{exc}）"
    if not data:
        return True, "对端直接关闭"
    if data[0] == 0x15 and len(data) != 16:
        return True, f"收到 TLS alert（{len(data)}B）"
    return False, f"收到 {len(data)}B 疑似明文响应: {data[:16]!r}"


def _find_curl() -> str | None:
    if os.environ.get("GO2CPP_TUNNEL_NO_CURL"):
        return None
    for name in ("curl", "curl.exe"):
        found = shutil.which(name)
        if found:
            return found
    return None


def _curl_get(curl: str, url: str, timeout: float) -> tuple[int | None, bytes]:
    try:
        proc = subprocess.run(
            [curl, "-sS", "--max-time", f"{timeout:g}", "-w", "\n%{http_code}", url],
            capture_output=True,
            timeout=timeout + 2,
        )
    except (OSError, subprocess.TimeoutExpired):
        return None, b""
    if proc.returncode != 0:
        return None, b""
    output = proc.stdout
    split = output.rfind(b"\n")
    if split < 0:
        return None, b""
    try:
        return int(output[split + 1:].strip()), output[:split]
    except ValueError:
        return None, b""


def _probe(url: str, curl: str | None, timeout: float = 3.0) -> tuple[int | None, bytes, str]:
    """返回 (HTTP 状态码, body, 使用的工具)；拿不到状态码时状态码为 None。"""
    if curl is not None:
        status, body = _curl_get(curl, url, timeout)
        if status is not None:
            return status, body, "curl"
    status, body = _http_get(url, timeout)
    return status, body, "urllib"


def _wait_online(url: str, timeout: float, client: subprocess.Popen,
                 curl: str | None, expect_body: bool):
    """等待公网 URL 可访问；client 提前退出立即返回失败。"""
    deadline = time.monotonic() + timeout
    status, body, tool = None, b"", "?"
    while time.monotonic() < deadline:
        if client.poll() is not None:
            return status, body, tool, False
        status, body, tool = _probe(url, curl)
        if expect_body:
            if status == 200 and _BODY.strip() in body:
                return status, body, tool, True
        elif status is not None:
            return status, body, tool, True
        time.sleep(0.1)
    return status, body, tool, False


def _tail(path: Path, lines: int = 10) -> str:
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
                _log("warn: 进程无法终止（可能有残留，请手动检查）")
    return proc.returncode


def _parse_local(spec: str) -> tuple[str, int]:
    """把 `<port>` 或 `host:port` 解析成 (host, port)。"""
    text = spec.strip()
    if not text:
        raise ValueError("--local 不能为空")
    if ":" in text:
        host, _, port_text = text.rpartition(":")
        if not host:
            host = "127.0.0.1"
    else:
        host, port_text = "127.0.0.1", text
    try:
        port = int(port_text)
    except ValueError as exc:
        raise ValueError(f"--local 端口不是整数: {spec}") from exc
    if not 1 <= port <= 65535:
        raise ValueError(f"--local 端口越界（1..65535）: {spec}")
    return host, port


def _print_banner() -> None:
    print("=" * 68)
    print(" tunnel 端到端演示：一条命令验证「本地服务 → 公网 URL」")
    print(" 自动选端口 · 起 server + client · 起本地目标 · curl 验证 · 清理")
    print("=" * 68)


def _print_failure_hints(stage: str, build_dir: Path | None) -> None:
    hints: list[str] = []
    if stage == "build":
        hints = [
            "先构建两端（任选其一）：",
            "  cmake -S . -B build -DCMAKE_BUILD_TYPE=Release",
            "  cmake --build build --target tunnel-server tunnel-client -j",
            "或指定已有构建目录：--build-dir <目录>（需含 tunnel-server / tunnel-client）",
        ]
    elif stage == "server":
        hints = [
            "检查控制端口是否被占用：--control-port <其它端口>",
            "确认二进制与当前系统匹配（Linux 用 ELF，Windows 用 .exe）",
            "看下方 server 日志尾部；公网部署还要放行控制端口（默认 7443）",
        ]
    elif stage == "client":
        hints = [
            "确认 tunnel-server 已启动且控制端口可连",
            "确认两端 token 一致（--token）与版本一致",
            "确认 --subdomain 未被其它客户端占用（换一个名字试）",
            "看下方 server / client 日志尾部",
        ]
    elif stage == "local":
        hints = [
            "先启动你的本地服务（例如 python3 -m http.server 8080）",
            "确认 --local 的 host:port 与应用监听地址一致",
        ]
    else:
        hints = ["看下方日志尾部；必要时加 --keep-logs 保留完整日志"]
    print("[tunnel-pair] 排查建议：", flush=True)
    for hint in hints:
        print(f"  - {hint}", flush=True)


def _print_success(public_url: str, local_desc: str, local_port: int,
                   subdomain: str, status: int | None, body: bytes,
                   curl_cmd: str | None, elapsed: float) -> None:
    print("=" * 68)
    print(f" PASS  tunnel 端到端成功（{elapsed:.2f}s）")
    print(f"   公网 URL : {public_url}")
    print(f"   本地目标 : {local_desc}")
    if status is not None:
        body_text = body.strip().decode("utf-8", errors="replace")
        # 用户服务可能返回 HTML/二进制，只在 body 短（内置演示）时展示
        suffix = f"（{body_text}）" if body_text and len(body_text) <= 80 else ""
        print(f"   curl 验证: HTTP {status}{suffix}")
    if curl_cmd:
        print(f"   等价命令 : {curl_cmd}")
    print(f"   对照 ngrok: ngrok http {local_port}")
    print(f"   对照 frp  : frps（VPS）+ frpc（本地 {local_port} → 远端 {subdomain}）")
    print("-" * 68)
    print(" 下一步：")
    print("   发布你自己的服务 : python3 tests/tunnel/run_pair.py --local 8080  # 换成你的端口")
    print("   公网 VPS 部署   : ./tunnel-server --public-port 8443 --control-port 7443 --token <token>")
    print("                     ./tunnel-client --server <vps-ip>:7443 --local 8080 \\")
    print("                         --subdomain shop --token <token>")
    print("   快速上手文档     : docs/modules/tunnel-quickstart.md")
    print("=" * 68)


def _run(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="run_pair.py",
        description="一条命令跑通 tunnel：自动选端口、起 server+client、起本地目标、"
                    "curl 验证公网 URL、清理。",
        epilog="示例: python3 tests/tunnel/run_pair.py --local 8080",
    )
    parser.add_argument(
        "--build-dir",
        default=os.environ.get("GO2CPP_BUILD_DIR"),
        help="构建目录（含 tunnel-server / tunnel-client）；缺省自动发现",
    )
    parser.add_argument("--server-exe", default=None, help="显式指定 tunnel-server 路径")
    parser.add_argument("--client-exe", default=None, help="显式指定 tunnel-client 路径")
    parser.add_argument(
        "--mingw-bin",
        default=os.environ.get("MINGW_BIN"),
        help="MinGW DLL 目录（加入子进程 PATH；Windows 默认 D:\\mingw64-13\\mingw64\\bin）",
    )
    parser.add_argument(
        "--local", "--local-port",
        dest="local",
        default=None,
        help="发布已运行的本地服务（端口或 host:port）；缺省用脚本内置演示目标",
    )
    parser.add_argument("--subdomain", default="shop", help="客户端申请的子域名（默认 shop）")
    parser.add_argument(
        "--server-ready-timeout",
        type=float,
        default=_DEFAULT_SERVER_TIMEOUT,
        help="server 控制端口就绪上限（秒，默认 5）",
    )
    parser.add_argument(
        "--client-timeout",
        type=float,
        default=_DEFAULT_CLIENT_TIMEOUT,
        help="client 上线等待上限（秒，默认 60）",
    )
    parser.add_argument("--control-port", type=int, default=0, help="0 = 自动选空闲端口")
    parser.add_argument("--public-port", type=int, default=0, help="0 = 自动选空闲端口")
    parser.add_argument("--keep-logs", action="store_true", help="保留两端日志文件")
    parser.add_argument(
        "--tls",
        action="store_true",
        help="启用 control/data 连接 TLS（自签证书；仅 Linux 构建）",
    )
    parser.add_argument(
        "--token",
        default=None,
        help="server/client 共享 token（缺省随机生成）",
    )
    parser.add_argument(
        "--no-curl",
        action="store_true",
        help="不用 curl，改用 Python urllib 探测",
    )
    args = parser.parse_args(argv)

    if args.no_curl:
        os.environ["GO2CPP_TUNNEL_NO_CURL"] = "1"

    _print_banner()

    # ---- 二进制定位 -------------------------------------------------------
    if args.server_exe or args.client_exe:
        server_exe = Path(args.server_exe).expanduser() if args.server_exe else None
        client_exe = Path(args.client_exe).expanduser() if args.client_exe else None
        build_dir = server_exe.parent if server_exe else client_exe.parent
    else:
        build_dir = Path(args.build_dir).expanduser().resolve() if args.build_dir else None
        if build_dir is None:
            build_dir, tried = _discover_build_dir()
            if build_dir is None:
                _log("FAIL 没找到可用的构建目录（缺 tunnel-server / tunnel-client）")
                if tried:
                    _log("已查找：" + "、".join(str(p) for p in tried[:6]))
                _print_failure_hints("build", None)
                return 2
            _log(f"构建目录 : {build_dir}（自动发现）")
        server_exe = _find_exe(build_dir, "tunnel-server")
        client_exe = _find_exe(build_dir, "tunnel-client")

    if server_exe is None or not server_exe.is_file():
        _log(f"FAIL 找不到 tunnel-server（build_dir={build_dir}）")
        _print_failure_hints("build", build_dir)
        return 2
    if client_exe is None or not client_exe.is_file():
        _log(f"FAIL 找不到 tunnel-client（build_dir={build_dir}）")
        _print_failure_hints("build", build_dir)
        return 2
    assert build_dir is not None

    if args.tls and (server_exe.suffix == ".exe" or client_exe.suffix == ".exe"):
        _log("FAIL --tls 仅支持 Linux 构建（Windows 侧 TLS 未实现，见 docs/reports/t3/tunnel-tls.md）")
        return 2

    # ---- 目标与端口 -------------------------------------------------------
    local_spec = args.local
    if local_spec:
        try:
            local_host, local_port = _parse_local(local_spec)
        except ValueError as exc:
            _log(f"FAIL {exc}")
            return 2
        local_desc = f"http://{local_host}:{local_port}/（你指定的服务）"
        expect_body = False
    else:
        local_host, local_port = "127.0.0.1", _free_port()
        local_desc = f"http://{local_host}:{local_port}/（脚本内置演示服务）"
        expect_body = True

    control_port = args.control_port or _free_port()
    public_port = args.public_port or _free_port()
    curl = _find_curl()

    _log(f"二进制   : {server_exe.name} + {client_exe.name}")
    token = args.token or os.urandom(8).hex()
    _log(f"端口     : control={control_port} public={public_port} local={local_port}")
    _log(f"探测工具 : curl（{curl}）" if curl else "探测工具 : urllib（系统无 curl）")

    env = dict(os.environ)
    env["PATH"] = os.pathsep.join(_path_prefix(args, server_exe) + [env.get("PATH", "")])
    log_dir = Path(tempfile.mkdtemp(prefix="tunnel-pair-"))
    server_log = log_dir / "server.log"
    client_log = log_dir / "client.log"
    server_env = dict(env)
    client_env = dict(env)
    tls_cert: Path | None = None
    tls_key: Path | None = None
    tls_openssl: str | None = None
    if args.tls:
        tls_openssl = _find_openssl()
        if tls_openssl is None:
            _log("FAIL --tls 需要 openssl 命令（生成自签证书与 s_client 验证）")
            shutil.rmtree(log_dir, ignore_errors=True)
            return 2
        try:
            tls_cert, tls_key = _generate_self_signed_cert(log_dir)
        except RuntimeError as exc:
            _log(f"FAIL {exc}")
            shutil.rmtree(log_dir, ignore_errors=True)
            return 2
        # 服务端：只对 control 监听端口要求 TLS，public 入口保持明文 HTTP。
        server_env.update({
            "GO2CPP_TUNNEL_TLS": "1",
            "GO2CPP_TUNNEL_TLS_CERT": str(tls_cert),
            "GO2CPP_TUNNEL_TLS_KEY": str(tls_key),
            "GO2CPP_TUNNEL_TLS_PORTS": str(control_port),
        })
        # 客户端：只对 server_host:server_port 启用 TLS；local Dial 保持明文。
        client_env.update({
            "GO2CPP_TUNNEL_TLS": "1",
            "GO2CPP_TUNNEL_TLS_SERVER": f"127.0.0.1:{control_port}",
            "GO2CPP_TUNNEL_TLS_CA": str(tls_cert),
            "GO2CPP_TUNNEL_TLS_SERVER_NAME": "127.0.0.1",
        })
        _log(f"tls          : 自签证书 {tls_cert.name}（CN/SAN=127.0.0.1）")
    server_out = client_out = None

    local_http: http.server.ThreadingHTTPServer | None = None
    server: subprocess.Popen | None = None
    client: subprocess.Popen | None = None
    outcome = 1
    server_rc: int | None = None
    client_rc: int | None = None
    started = time.monotonic()
    public_url = f"http://127.0.0.1:{public_port}/{args.subdomain}/"
    try:
        # step1: 本地目标服务
        if local_spec:
            _step(1, 6, f"确认本地服务 {local_host}:{local_port}")
            if not _wait_tcp(local_host, local_port, 5.0):
                _log(f"FAIL 本地服务 {local_host}:{local_port} 连不上")
                _log("先启动你的服务（例如 python3 -m http.server 8080），再重跑本脚本")
                _print_failure_hints("local", build_dir)
                outcome = 2
                return outcome
            _log(f"local target : {local_desc}")
        else:
            _step(1, 6, "启动本地 HTTP 目标（内置演示服务）")
            local_http = http.server.ThreadingHTTPServer((local_host, local_port), _TargetHandler)
            threading.Thread(target=local_http.serve_forever, daemon=True).start()
            _log(f"local target : {local_desc}  /  -> 200 {_BODY.strip().decode()}")

        # step2: server 先起
        _step(2, 6, "启动 tunnel-server（公网侧）")
        server_out = server_log.open("wb")
        server = subprocess.Popen(
            [
                str(server_exe),
                "--control-host", "127.0.0.1",
                "--public-host", "127.0.0.1",
                "--display-host", "127.0.0.1",
                "--control-port", str(control_port),
                "--public-port", str(public_port),
                "--token", token,
            ],
            cwd=_cwd_for(server_exe),
            stdout=server_out,
            stderr=subprocess.STDOUT,
            env=server_env,
        )
        _log(f"server start : {server_exe.name} control={control_port} public={public_port}")

        # step3: control 端口就绪
        _step(3, 6, f"等待控制端口 {control_port} 就绪（最多 {args.server_ready_timeout:g}s）")
        ready_started = time.monotonic()
        if not _wait_listen(control_port, args.server_ready_timeout, server):
            _log(f"FAIL server 控制端口 {control_port} 在 "
                 f"{args.server_ready_timeout:g}s 内未就绪（rc={server.poll()}）")
            _log(f"server 日志尾部:\n{_tail(server_log)}")
            _print_failure_hints("server", build_dir)
            return 1
        _log(f"server ready : control {control_port} 就绪（{time.monotonic() - ready_started:.2f}s）")

        # step3.5: TLS 证书可见 + 明文端口拒绝（--tls）
        tls_subject = ""
        tls_plaintext = ""
        if args.tls:
            assert tls_openssl is not None and tls_cert is not None
            tls_subject = _tls_certificate_subject(tls_openssl, control_port, tls_cert)
            if not tls_subject:
                _log("FAIL openssl s_client 未能验证 control 端口证书")
                _log(f"server 日志尾部:\n{_tail(server_log)}")
                return 1
            rejected, tls_plaintext = _tls_plaintext_rejected(control_port)
            if not rejected:
                _log(f"FAIL 明文探测 control 端口未被拒绝: {tls_plaintext}")
                return 1
            _log(f"tls verify   : {tls_subject}")
            _log(f"tls plaintext: 已拒绝（{tls_plaintext}）")

        # step4: client 连入
        _step(4, 6, "启动 tunnel-client（NAT 后的本地侧）")
        client_out = client_log.open("wb")
        client = subprocess.Popen(
            [
                str(client_exe),
                "--server", f"127.0.0.1:{control_port}",
                "--local", local_spec or f"127.0.0.1:{local_port}",
                "--subdomain", args.subdomain,
                "--token", token,
            ],
            cwd=_cwd_for(client_exe),
            stdout=client_out,
            stderr=subprocess.STDOUT,
            env=client_env,
        )
        _log(f"client start : {client_exe.name} --server 127.0.0.1:{control_port} "
             f"--local {local_spec or f'127.0.0.1:{local_port}'}")

        # step5: 公网 URL 探测
        _step(5, 6, f"curl 等待公网 URL 上线（最多 {args.client_timeout:g}s）")
        online_started = time.monotonic()
        status, body, tool, ok = _wait_online(
            public_url, args.client_timeout, client, curl, expect_body)
        if not ok:
            _log(f"FAIL GET {public_url} -> {status} body={body[:80]!r} "
                 f"（{time.monotonic() - online_started:.2f}s，client rc={client.poll()}）")
            _log(f"server 日志尾部:\n{_tail(server_log)}")
            _log(f"client 日志尾部:\n{_tail(client_log)}")
            _print_failure_hints("client", build_dir)
            return 1
        elapsed = time.monotonic() - started
        _log(f"online       : GET {public_url} -> {status}（{tool}，"
             f"{time.monotonic() - online_started:.2f}s）")

        # step6: 404 透传（仅内置目标；用户服务语义未知，不假设）
        if expect_body:
            _step(6, 6, "验证未知路径 404 透传")
            missing_url = f"http://127.0.0.1:{public_port}/{args.subdomain}/missing"
            missing_status, _, _ = _probe(missing_url, curl, timeout=5.0)
            if missing_status != 404:
                _log(f"FAIL GET {missing_url} -> {missing_status}（期望本地 404 透传）")
                _log(f"client 日志尾部:\n{_tail(client_log)}")
                return 1
            _log(f"passthrough  : GET {missing_url} -> 404（本地 404 正确透传）")
        else:
            _step(6, 6, "跳过 404 透传校验（--local 模式不臆测用户服务语义）")

        if args.tls:
            _log("tls          : control/data 连接已强制 TLS（握手 + 证书校验通过）")
        outcome = 0
        status_for_summary = status
        curl_cmd = None
        if curl:
            curl_cmd = f"curl -sS -o /dev/null -w '%{{http_code}}' {public_url}"
        _print_success(public_url, local_desc, local_port, args.subdomain,
                       status_for_summary, body, curl_cmd, elapsed)
    except KeyboardInterrupt:
        _log("收到 Ctrl-C，正在清理…")
        outcome = 130
    finally:
        # 收尾：client 先停，server 最后停
        client_rc = _stop(client)
        server_rc = _stop(server)
        for stream in (server_out, client_out):
            if stream is not None:
                stream.close()
        if local_http is not None:
            local_http.shutdown()
            local_http.server_close()

    if outcome != 0:
        _log(f"server 日志尾部:\n{_tail(server_log)}")
        _log(f"client 日志尾部:\n{_tail(client_log)}")
    _log(f"rc           : server={server_rc}（由 launcher 终止） "
         f"client={client_rc}（由 launcher 终止）")
    keep_logs = args.keep_logs or outcome != 0
    if keep_logs:
        _log(f"日志目录: {log_dir}（排查后可删除）")
    else:
        shutil.rmtree(log_dir, ignore_errors=True)
    return outcome


def main(argv: list[str] | None = None) -> int:
    """统一出口：任何失败都打印可复制的 FAIL 行与退出码。"""
    code = _run(argv)
    _log("PASS rc=0" if code == 0 else f"FAIL rc={code}")
    return code


if __name__ == "__main__":
    sys.exit(main())
