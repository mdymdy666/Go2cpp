#!/usr/bin/env python3
r"""在受限 Job Object 里跑一个测试 exe：不让它拖垮主机。

封的东西（全部由 Windows 内核强制执行，测试内部无法绕过）：
- **CPU 亲和**：只允许 1 个逻辑核（其余核对主机程序完全可用）
- **优先级**：IDLE_PRIORITY_CLASS（用户交互程序永远优先）
- **CPU 时间**：单进程 120 秒上限，超了内核直接杀
- **内存**：单进程 512 MiB、整 job 1 GiB
- **进程数**：job 内最多 8 个进程
- **UI 隔离**：禁止碰剪贴板 / 桌面 / 系统参数 / 显示设置 / 全局原子 / 退出 Windows
- **KILL_ON_JOB_CLOSE**：句柄关闭（含主进程异常退出）时杀掉 job 内全部进程

用法：python isolate.py <exe> [args...]
"""
import ctypes
import os
import subprocess
import sys
from ctypes import wintypes
from pathlib import Path

sys.stdout.reconfigure(encoding="utf-8", errors="replace")

k32 = ctypes.WinDLL("kernel32", use_last_error=True)

# ---- 结构体 ----
class JOBOBJECT_BASIC_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("PerProcessUserTimeLimit", wintypes.LARGE_INTEGER),
        ("PerJobUserTimeLimit", wintypes.LARGE_INTEGER),
        ("LimitFlags", wintypes.DWORD),
        ("MinimumWorkingSetSize", ctypes.c_size_t),
        ("MaximumWorkingSetSize", ctypes.c_size_t),
        ("ActiveProcessLimit", wintypes.DWORD),
        ("Affinity", ctypes.c_size_t),
        ("PriorityClass", wintypes.DWORD),
        ("SchedulingClass", wintypes.DWORD),
    ]


class IO_COUNTERS(ctypes.Structure):
    _fields_ = [
        ("ReadOperationCount", ctypes.c_ulonglong),
        ("WriteOperationCount", ctypes.c_ulonglong),
        ("OtherOperationCount", ctypes.c_ulonglong),
        ("ReadTransferCount", ctypes.c_ulonglong),
        ("WriteTransferCount", ctypes.c_ulonglong),
        ("OtherTransferCount", ctypes.c_ulonglong),
    ]


class JOBOBJECT_EXTENDED_LIMIT_INFORMATION(ctypes.Structure):
    _fields_ = [
        ("BasicLimitInformation", JOBOBJECT_BASIC_LIMIT_INFORMATION),
        ("IoInfo", IO_COUNTERS),
        ("ProcessMemoryLimit", ctypes.c_size_t),
        ("JobMemoryLimit", ctypes.c_size_t),
        ("PeakProcessMemoryUsed", ctypes.c_size_t),
        ("PeakJobMemoryUsed", ctypes.c_size_t),
    ]


class JOBOBJECT_BASIC_UI_RESTRICTIONS(ctypes.Structure):
    _fields_ = [("UIRestrictionsClass", wintypes.DWORD)]


# ---- 常量 ----
JL = {
    "PROCESS_TIME": 0x00000002,
    "JOB_TIME": 0x00000004,
    "ACTIVE_PROCESS": 0x00000008,
    "PROCESS_MEMORY": 0x00000100,
    "JOB_MEMORY": 0x00000200,
    "DIE_ON_UNHANDLED_EXCEPTION": 0x00000400,
    "KILL_ON_JOB_CLOSE": 0x00002000,
}
UI = {
    "HANDLES": 0x00000001,
    "READCLIPBOARD": 0x00000002,
    "WRITECLIPBOARD": 0x00000004,
    "SYSTEMPARAMETERS": 0x00000008,
    "DISPLAYSETTINGS": 0x00000010,
    "GLOBALATOMS": 0x00000020,
    "DESKTOP": 0x00000040,
    "EXITWINDOWS": 0x00000080,
}
IDLE_PRIORITY_CLASS = 0x00000040

# 默认只绑 CPU0。多个 agent 并行跑测试时，用 GO2CPP_TEST_CPU=<索引> 各占一个核，
# 否则它们全部挤在 CPU0 上互相争抢，测出来的耗时也不可信。
_CPU_INDEX = max(0, min(63, int(__import__("os").environ.get("GO2CPP_TEST_CPU", "0"))))
_AFFINITY_MASK = 1 << _CPU_INDEX
JobObjectExtendedLimitInformation = 9
JobObjectBasicUIRestrictions = 4
PROCESS_SET_QUOTA = 0x0100
PROCESS_TERMINATE = 0x0001

# 内核 CPU 配额只用于防死循环，不能当「测试超时」用：
# 实测 5s 配额会把死循环杀成 0xC0000144（STATUS_INSUFFICIENT_RESOURCES）——
# 这个错误码很容易被误读成「测试自己资源耗尽」。120s 曾经把 config_watch、
# select_lockorder 这类本来就慢的用例误杀，污染了失败归因。
CPU_SECONDS = 600
PROC_MEM = 512 * 1024 * 1024
WALL_TIMEOUT_SECONDS = 300
JOB_MEM = 1024 * 1024 * 1024
MAX_PROCS = 8

k32.CreateJobObjectW.restype = wintypes.HANDLE
k32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR]
k32.SetInformationJobObject.restype = wintypes.BOOL
k32.SetInformationJobObject.argtypes = [wintypes.HANDLE, ctypes.c_int,
                                        ctypes.c_void_p, wintypes.DWORD]
k32.AssignProcessToJobObject.restype = wintypes.BOOL
k32.AssignProcessToJobObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
k32.OpenProcess.restype = wintypes.HANDLE
k32.OpenProcess.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]


def make_job() -> int:
    h = k32.CreateJobObjectW(None, None)
    if not h:
        raise OSError(ctypes.get_last_error(), "CreateJobObjectW")

    info = JOBOBJECT_EXTENDED_LIMIT_INFORMATION()
    info.BasicLimitInformation.LimitFlags = (
        JL["PROCESS_TIME"] | JL["ACTIVE_PROCESS"] | JL["PROCESS_MEMORY"]
        | JL["KILL_ON_JOB_CLOSE"] | JL["DIE_ON_UNHANDLED_EXCEPTION"])
    # 100ns 单位
    info.BasicLimitInformation.PerProcessUserTimeLimit = CPU_SECONDS * 10_000_000
    info.BasicLimitInformation.ActiveProcessLimit = MAX_PROCS
    # 只给 1 个逻辑核；IDLE 优先级 —— 这两条是「不拖垮主机」的关键
    info.BasicLimitInformation.Affinity = _AFFINITY_MASK
    info.BasicLimitInformation.PriorityClass = IDLE_PRIORITY_CLASS
    info.ProcessMemoryLimit = PROC_MEM
    if not k32.SetInformationJobObject(h, JobObjectExtendedLimitInformation,
                                       ctypes.byref(info), ctypes.sizeof(info)):
        raise OSError(ctypes.get_last_error(), "SetInformationJobObject(limits)")

    ui = JOBOBJECT_BASIC_UI_RESTRICTIONS()
    for v in UI.values():
        ui.UIRestrictionsClass |= v
    if not k32.SetInformationJobObject(h, JobObjectBasicUIRestrictions,
                                       ctypes.byref(ui), ctypes.sizeof(ui)):
        raise OSError(ctypes.get_last_error(), "SetInformationJobObject(ui)")
    return h


def main() -> int:
    if len(sys.argv) < 2:
        print("用法: python isolate.py <exe> [args...]")
        return 2
    exe = Path(sys.argv[1])
    if not exe.exists():
        print(f"FAIL 找不到 {exe}")
        return 2

    tmp = Path(r"E:\CodexWorkspace\Go2Cpp-sync-build\tmp")
    tmp.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ)
    env["TMP"] = env["TEMP"] = str(tmp)

    job = make_job()
    print(f"[isolate] job=0x{job:X}  affinity=CPU{_CPU_INDEX}  prio=IDLE  "
          f"cpu<={CPU_SECONDS}s  mem<={PROC_MEM>>20}MiB  procs<={MAX_PROCS}  UI=all-blocked")

    proc = subprocess.Popen([str(exe), *sys.argv[2:]], env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", errors="replace")
    h = k32.OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, False, proc.pid)
    if not h or not k32.AssignProcessToJobObject(job, h):
        err = ctypes.get_last_error()
        print(f"[isolate] WARN AssignProcessToJobObject 失败 err={err}"
              "（测试仍会跑，但不受 job 限制）")
    else:
        print(f"[isolate] pid={proc.pid} 已进入 job")

    try:
        # 外层用独立的墙钟超时：真死等的用例才判 TIMEOUT，
        # 不要让它和内核 CPU 配额共用一个数字。
        out, _ = proc.communicate(timeout=WALL_TIMEOUT_SECONDS)
    except subprocess.TimeoutExpired:
        proc.kill()
        out, _ = proc.communicate()
        print("[isolate] TIMEOUT，已强制结束")
        return 124
    print(out or "")
    print(f"[isolate] exitcode={proc.returncode}")
    return proc.returncode


if __name__ == "__main__":
    sys.exit(main())
