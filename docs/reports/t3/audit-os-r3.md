# os 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 挑战 R1/R2 结论

| 挑战 | 结果 |
|---|---|
| 「shm 桩契约完整」是否等于「os 可用」 | 否：桩只覆盖 Windows；Linux 实现（shm.cpp 剩余 680+ 行）未读，POSIX 路径的 mmap/munmap/futex 未审 |
| O1 是否真会触发 | 需要调用方传 `SIZE_MAX`；`RequiredBytes` 是 `noexcept` 纯函数，实际调用方通常传容量常量，故 P3 影响极低；但**数学上溢出成立** |
| O2 的宏边界 | 未确认 `#ifdef _WIN32` 起止行；若 `Unsupported` 在非 Windows 也被编译，则文案误导。本轮未读文件头 1-20 行之外的宏结构，**不能判定** |
| `docs/WindowsCantDo` 是否存在 | 未验证；若不存在则错误文案指向失效文档（P3 文档缺陷） |

## 未覆盖分支

- `SharedMemory::Resize` 的 Linux 实现、`RingBuffer` 的读写指针/回绕逻辑（shm.cpp:120-804）未读；
- `src/os/proc.cpp`（2532 行）、`file.cpp`（1565 行）、`channel.cpp`（2146 行）未读；
- monitor 子目录（约 5k 行）未读。

## 已修声称复核

- 本轮未涉及 os 的「已修」声称；shm 桩是设计性未实现，不是回归。

## R3 结论

os 的 R1/R2 只覆盖 shm 的 Windows 桩（<3%），**不能作为模块级结论**。P3 三条中仅 O1 数学成立。建议后续专项审 Linux shm 与 proc/file。
