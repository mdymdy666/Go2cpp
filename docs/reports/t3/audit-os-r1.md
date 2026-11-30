# os 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/os`（24,780 行，含 monitor 子目录）、`include/go2cpp/os`（5 hpp）。本轮只精读 `src/os/shm.cpp:20-120`（Windows 桩），覆盖 <3%。
- 已知：shm 桩契约是已知项，本轮核对契约一致性。

## 缺陷

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| O1 | P3 | `src/os/shm.cpp:110-115` | `RingBuffer::RequiredBytes(capacity)` 返回 `(capacity==0?64:capacity)+64`，`capacity==SIZE_MAX` 时无符号溢出回绕为 63 | Windows 桩下调用方若按返回值分配，得到小于最小布局的尺寸；极端输入才触发 |
| O2 | P3 | `src/os/shm.cpp:44-47` | `Unsupported` 的错误文案硬编码「Windows 上未实现」，但函数本身在 `#ifdef _WIN32` 分支外也可达（需确认编译条件） | 若非 Windows 分支误用会给出误导性错误；本轮未确认宏边界 |
| O3 | P3 | `src/os/shm.cpp:100-109` | `Close()` 只清 `m_data/m_size/m_fd`，不 `munmap`（Windows 分支无映射，合理）；POSIX 分支是否有对应 munmap 未读 | 未确认，标未核 |

## 已确认契约一致

- `Create/Open/Unlink/Resize/Init/Attach` 六个入口统一返回 `MakeError(ProcErrorCode::kUnsupported, ENOSYS, 中文说明, "os::<name>")`（shm.cpp:36-47、84-101）。
- 失败时 `*out` 被重置为默认对象（:75-81、:84-91），不泄漏半初始化状态。
- `RequiredBytes` 在 Windows 桩下仍返回非 0（:110-115），避免调用方除零/提前判「无需分配」——这是有意契约。

## 未覆盖

- Linux 实现（shm.cpp 804 行的主体）未读；
- proc/file/dir/monitor/supervisor 等 20+ 文件全未读；
- 未跑 os 测试。

## R1 结论

0 P0/P1；3 个 P3（O1 真实但极端，O2/O3 未确认）。**本轮只审了 shm 的 Windows 桩，不能代表整个 os 模块。**
