# path 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/path/filepath.cpp`（1373）、`path.cpp`（292）、`match_impl.hpp`（313）、`include/go2cpp/path/*.hpp`。
- 报告 `module/path.md` 列 D1-D7；本轮重点复核 D1，发现**报告与代码矛盾**。

## 缺陷

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| D1（复核） | — | `src/path/filepath.cpp:468-478` | 报告称「绝对链接重置 vol 时 vol_len 漏了，`..` 无根边界」，但当前代码明确 `vol="/"; vol_len=1; dest=vol; end=1;` 且注释解释原因 | **报告 D1 与当前代码矛盾**：要么已修而报告未更新，要么报告基于旧版本；当前 HEAD 未见该缺陷 |
| P1 | P3 | `src/path/filepath.cpp:376-379` | `EvalSymlinksPosix` 的 `links_walked` 上限 255 在循环内递增，但符号链接链 + `..` 组合是否都计数未逐行确认 | 极端链可能绕过上限；未验证 |
| P2 | P3 | `src/path/path.cpp:72-74` | 报告 D3：`LazyBuffer::Append` 在 `m_width == m_buffer.size()` 时写 size() 位置（UB），本轮未读该段确认 | 未复核，标未核 |

## 已确认正确

- `Clean` 的 Windows/Posix 双分支以 `#ifdef _WIN32` 分隔（filepath.cpp:115-245），WSL 下仅编译 Posix 分支。
- `EvalSymlinksPosix` 失败时 `*out` 保持空（:360-364 注释 + 实现先 clear）。

## 未覆盖

- `filepath.cpp` 1373 行只读 360-385、460-480 两段；`Glob/Walk/Rel/Abs` 未读；
- `path.cpp` 的 `JoinElements/LazyBuffer` 未读；
- 未跑 path 测试（报告称 42/42 API、79 行补测）。

## R1 结论

0 P0/P1 新发现；D1 报告与代码矛盾（**关键发现**）；P1/P2 两个 P3 未核。
