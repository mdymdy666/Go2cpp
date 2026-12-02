# -*- coding: utf-8 -*-
"""F18 测试数据隔离公共模块。

规则（详见 scripts/README-test-isolation.md）：
  - 测试脚本默认只读写 /tmp/douyin-test-<script>/douyin.db；
  - 真库 data/douyin.db 只有在显式 --use-real-db 且二次确认后才使用；
  - 真库到副本一律用 sqlite3 backup API（WAL 一致快照，裸 cp 会丢 WAL 数据）；
  - 副本的 media 软链到真库 media（只读），避免复制大文件。

本模块只被 scripts/*.py 引用，不参与服务端构建。
"""
from __future__ import annotations

import contextlib
import os
import shutil
import signal
import socket
import sqlite3
import subprocess
import sys
import time
import urllib.request
from pathlib import Path

SCRIPTS = Path(__file__).resolve().parent
ROOT = SCRIPTS.parent
REAL_DATA = ROOT / "data"
REAL_DB = REAL_DATA / "douyin.db"
TMP_ROOT = Path(os.environ.get("DOUYIN_TEST_TMP", "/tmp"))
CONFIRM_ENV = "DOUYIN_TEST_REAL_DB_CONFIRM"
REAL_BASE = "http://127.0.0.1:30080"


def _safe_name(script: str) -> str:
    """把脚本名压成目录名安全字符。"""
    return "".join(c if (c.isalnum() or c in "-_") else "-" for c in script)


def script_work(script: str) -> Path:
    """返回脚本专属临时目录（/tmp/douyin-test-<script>）。"""
    return TMP_ROOT / ("douyin-test-" + _safe_name(script))


def _checked_work(work: Path) -> Path:
    """只允许删除 /tmp/douyin-test-*，防止误删真库或用户目录。"""
    resolved = work.resolve()
    root = TMP_ROOT.resolve()
    if resolved.parent != root or not resolved.name.startswith("douyin-test-"):
        raise RuntimeError(f"拒绝操作非隔离目录: {resolved}")
    return resolved


def copy_db(src: Path = REAL_DB, dst: Path | None = None) -> Path:
    """用 SQLite backup API 复制数据库（含 WAL 未 checkpoint 数据）。"""
    src = Path(src).resolve()
    if dst is None:
        raise ValueError("copy_db 需要目标路径")
    dst = Path(dst)
    dst.parent.mkdir(parents=True, exist_ok=True)
    for suffix in ("", "-wal", "-shm"):
        Path(str(dst) + suffix).unlink(missing_ok=True)
    src_conn = sqlite3.connect(f"file:{src}?mode=ro", uri=True, timeout=30)
    dst_conn = sqlite3.connect(str(dst), timeout=30)
    try:
        src_conn.backup(dst_conn)
    finally:
        src_conn.close()
        dst_conn.close()
    return dst


def _prepare_media(work: Path, mode: str) -> None:
    """按模式准备 work/media：

    - link：整体软链（只读测试脚本，最省空间）；
    - overlay：videos 用硬链接、其余软链（服务可能上传写新文件，避免写穿真 media）；
    - empty：空目录（seed 重新生成）；
    - copy：完整复制（会覆盖已有媒体文件的运维脚本，绝不写穿真库）。
    """
    real = REAL_DATA / "media"
    target = work / "media"
    if target.is_symlink() or target.is_file():
        target.unlink()
    elif target.exists():
        shutil.rmtree(target)
    if not real.is_dir():
        target.mkdir()
        return
    if mode == "link":
        target.symlink_to(real, target_is_directory=True)
    elif mode == "empty":
        target.mkdir()
    elif mode == "copy":
        shutil.copytree(real, target, symlinks=True)
    elif mode == "overlay":
        target.mkdir()
        for entry in real.iterdir():
            dst = target / entry.name
            if entry.name == "videos" and entry.is_dir():
                dst.mkdir()
                for item in entry.iterdir():
                    if item.is_file():
                        os.link(item, dst / item.name)
                    elif item.is_dir():
                        (dst / item.name).symlink_to(item, target_is_directory=True)
            else:
                dst.symlink_to(entry, target_is_directory=entry.is_dir())
    else:
        raise ValueError(f"未知 media 模式: {mode}")


def prepare_data(script: str, *, from_real: bool = True, media: str = "link") -> Path:
    """重建脚本隔离目录；from_real=False 用于 seed 这类要空库的脚本。"""
    work = _checked_work(script_work(script))
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    if from_real and REAL_DB.is_file():
        copy_db(REAL_DB, work / "douyin.db")
    _prepare_media(work, media)
    return work


def confirm_real_db(script: str) -> None:
    """使用真库前的二次确认；非交互环境须显式设 DOUYIN_TEST_REAL_DB_CONFIRM=1。"""
    if os.environ.get(CONFIRM_ENV) == "1":
        return
    if sys.stdin.isatty():
        answer = input(f"[{script}] 注意：将使用真库 {REAL_DB}。输入 REAL 继续：")
        if answer.strip() == "REAL":
            return
    raise SystemExit(
        f"[{script}] 已拒绝写真库：需要 --use-real-db 且确认；"
        f"自动化场景请设 {CONFIRM_ENV}=1（仅限明确要改真库的运维操作）。")


def resolve_db(
    script: str,
    db_arg: str | None = None,
    *,
    data_dir: bool = False,
    use_real_db: bool = False,
    from_real: bool = True,
    media: str = "link",
) -> tuple[Path, Path]:
    """解析 --db/--data-dir：默认隔离副本，显式真库必须确认。

    返回 (db_path, data_dir_path)。
    """
    if use_real_db:
        confirm_real_db(script)
        return REAL_DB, REAL_DATA
    if db_arg:
        path = Path(db_arg).resolve()
        # 显式把参数指到真库也视为 opt-in，仍需二次确认。
        if path == REAL_DB.resolve() or (data_dir and path == REAL_DATA.resolve()):
            confirm_real_db(script)
            return REAL_DB, REAL_DATA
        return (path / "douyin.db", path) if data_dir else (path, path.parent)
    work = prepare_data(script, from_real=from_real, media=media)
    return work / "douyin.db", work


def find_binary() -> Path:
    """查找 douyin 可执行文件：DOUYIN_BIN > 最新 .build-*/.../douyin。"""
    env = os.environ.get("DOUYIN_BIN")
    if env and Path(env).is_file():
        return Path(env)
    candidates = sorted(
        ROOT.parents[3].glob(".build-*/user/modules/app/douyin/douyin"),
        key=lambda p: p.stat().st_mtime,
        reverse=True,
    )
    candidates = [p for p in candidates if p.is_file()]
    if not candidates:
        raise RuntimeError("找不到 douyin 二进制；请先构建或设 DOUYIN_BIN")
    return candidates[0]


def port_in_use(port: int, host: str = "127.0.0.1") -> bool:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.settimeout(0.3)
        return sock.connect_ex((host, port)) == 0


def health(base: str, timeout: float = 1.0) -> bool:
    try:
        with urllib.request.urlopen(base + "/healthz", timeout=timeout) as resp:
            return resp.status == 200
    except Exception:
        return False


class IsolatedService:
    """自起隔离服务；退出时 stop() 停进程，数据默认保留便于排查。"""

    def __init__(self, base: str, work: Path, proc: subprocess.Popen | None):
        self.base = base
        self.work = work
        self.proc = proc

    def stop(self) -> None:
        if self.proc is None:
            return
        with contextlib.suppress(ProcessLookupError):
            os.killpg(os.getpgid(self.proc.pid), signal.SIGTERM)
        try:
            self.proc.wait(timeout=8)
        except subprocess.TimeoutExpired:
            with contextlib.suppress(ProcessLookupError):
                os.killpg(os.getpgid(self.proc.pid), signal.SIGKILL)
        self.proc = None

    def cleanup(self) -> None:
        """删除隔离目录（仅在明确调用时）。"""
        self.stop()
        work = _checked_work(self.work)
        if work.exists():
            shutil.rmtree(work)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.stop()
        return False


def start_service(script: str, port: int, *, work: Path | None = None) -> IsolatedService:
    """复制真库 + 软链 media + 写 config + 起独立二进制并等健康检查。"""
    if port_in_use(port):
        raise RuntimeError(f"端口 {port} 已被占用；拒绝复用他人服务（可能连真库）")
    work = _checked_work(work or prepare_data(script, media="overlay"))
    binary = work / ("douyin-" + _safe_name(script))
    shutil.copy2(find_binary(), binary)
    binary.chmod(0o755)
    (work / "config.ini").write_text(
        "host = 127.0.0.1\n"
        f"port = {port}\n"
        f"data_dir = {work}\n"
        f"schema_path = {ROOT / 'store/schema.sql'}\n"
        f"static_dir = {ROOT / 'static'}\n"
        "workers = 8\n",
        encoding="utf-8",
    )
    log = (work / "server.log").open("wb")
    proc = subprocess.Popen(
        [str(binary), "--serve", "--config", str(work / "config.ini")],
        cwd=str(ROOT), stdout=log, stderr=subprocess.STDOUT, start_new_session=True,
    )
    (work / "server.pid").write_text(str(proc.pid))
    base = f"http://127.0.0.1:{port}"
    for _ in range(80):
        if proc.poll() is not None:
            raise RuntimeError(f"douyin-{script} 启动失败，见 {work / 'server.log'}")
        if health(base):
            return IsolatedService(base, work, proc)
        time.sleep(0.25)
    proc.kill()
    raise RuntimeError(f"douyin-{script} 20s 内未就绪，见 {work / 'server.log'}")


def use_service(script: str, port: int, use_real_db: bool = False) -> IsolatedService:
    """默认返回自起隔离服务；--use-real-db 时确认后连 30080（不启进程）。"""
    if use_real_db:
        confirm_real_db(script)
        return IsolatedService(REAL_BASE, REAL_DATA, None)
    return start_service(script, port)
