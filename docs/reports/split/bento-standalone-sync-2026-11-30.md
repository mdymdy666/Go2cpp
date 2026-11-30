# bento-standalone 同步报告（2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 结论
bento 本轮**无源码实质改动**：`frame`/BWE 与主仓仅命名空间/路径差异（`frame.cpp` 28 行全为
`g2cbento` 替换）。B4/B6 的四类测试已在 standalone `tests/test_bc.cpp`（1e6 反馈、10 万随机、
3 场景、混合+变异锚点）。干净 build rc=0，ctest **5/5**、**106,291 checks / 0**，3 示例 rc=0。

## 澄清与同步内容（命名空间 `g2cbento`）
| 项 | 结论 |
|---|---|
| `479ef16` | 主仓注册 BWE/frame 四类测试；standalone 已注册 `bento_core_bc` |
| `131aff1` | 测试与 bench 内容；`tests/test_bc.cpp` 即 `test_bwe_frame_bc.cpp` 的 `g2cbento` 版 |
| `3fc068f` | `link_server` 串行化；standalone 未纳入 link_server，**不适用** |
| `5162afa` / `b5878ba` | **不是 bento**：前者 docs matrix B 列，后者 io 性能；不属 A9 |
| 源码 | `frame.cpp`/`bwe_gcc.cpp`/`congestion.cpp` 等与主仓仅命名空间差异，无待同步优化 |

## 验证（干净 build，GCC 13.3.0，Release）
```bash
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4 && ctest --test-dir build --output-on-failure
```
- build rc=0（0 error）；ctest **5/5 passed**（3.44 s）
- checks：`bento_test_bc` **106,214 / 0**、`bento_test_core` **77 / 0**，合计 **106,291 / 0**
- 示例 `frame_roundtrip` / `bwe_trace` / `bwe_vs_bbr` **3/3 rc=0**（ctest 内同样 3 项通过）

## 数字口径（不冒充）
主仓 `2,807,120 checks` 是 bento **全模块**（含 link/link_server/ws/http/relay/peer_hub 等
standalone 未纳入的子系统）；本 standalone 是确定性核心子集（6 TU），数字为 **106,291 / 0**。
- 未做：全模块 2,807,120 复现需纳入 socket/平台层子系统，超出「bento_core 裁剪」范围。
- 风险：低——本轮未改源码；回滚 = 无变更。
- 下一步：如需全模块数字，另立任务纳入 link/ws/http 依赖闭包后在主仓 `.build-*` 复跑。
