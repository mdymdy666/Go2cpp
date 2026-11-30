# p2p-standalone 九阶段同步报告（2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 结论
主仓 p2p 的 P1/P2-1 修复（`ac59e31`，在 standalone 生成后提交）已同步到 p2p-standalone。
干净 build rc=0，ctest **6/6**、**1,047,156 checks / 0**，3 示例 rc=0。
本轮 `8732519` 只改 `bench_turn_vs_coturn.cpp` 与 `p2p.md`，**无 p2p 源码改动**；
任务里提到的 `9e7f089` 实为 io（`src/network/io.cpp`），不属于 p2p。

## 同步内容（命名空间 `g2cp2p`）
| 文件 | 变更 | 说明 |
|---|---|---|
| `include/p2p/stun_message.hpp` | +19 | MESSAGE-INTEGRITY 右开扫描边界与 `has_message_integrity()` |
| `src/p2p/stun_message.cpp` | +27 | 属性扫描止于首个 M-I；M-I 不计入 attribute_count/find |
| `include/p2p/turn_rfc.hpp` | +25 | `PendingDatagram` + `DecodeDataPlaneDatagram`（控制面期间数据面暂存） |
| `src/p2p/turn_rfc.cpp` | +310 | 控制面/数据面交替读 socket、有界队列、Refresh 并发修复 |
| `tests/test_turn_allocate.cpp` | 972→1,134 | 用例 13：并发 Refresh + RecvFrom（1e4 包不丢不乱序） |
| `tests/test_turn_permission.cpp` | 新增 1,121 | 权限/ChannelBind/nonce/多用户 5 条 RFC 用例 |
| `CMakeLists.txt` | +1 | 注册 `test_turn_permission` |

保留差异：命名空间 `g2cp2p`、include `p2p/`、闭包 `p2p/detail/{hash,platform}`；`go2cpp` 残留 0。

## 验证（干净 build，GCC 13.3.0，Release）
```bash
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8 && ctest --test-dir build --output-on-failure
```
- build rc=0（0 error）；ctest **6/6 passed**（34.76 s）
- checks：test_stun 2,339；turn_allocate 10,284；turn_permission **267（新增）**；
  turn_rfc_stress 72；interprocess 4；p2p_cross 1,034,190；合计 **1,047,156 / 0**
- 示例 `stun_bind` / `turn_allocate` / `punch_pair` **3/3 rc=0**

## 未做 / 风险 / 下一步
- 未做：`bench_turn_vs_coturn.cpp`（`8732519`，同机 coturn 0.900–0.959x）未移植——需同机 coturn，standalone 无 bench 目标。
- 未做：Windows/MSVC 未实测（沿用 WSL2/GCC 13.3 验证）。
- 风险：`turn_rfc.cpp` 改动 310 行（控制面/数据面交替 + 有界队列）；回滚 = 按 `ec5fcf4` 快照重放 4 个源文件。
- 下一步：若需 coturn 对照，在主仓 `.build-*` 跑 `bench_turn_vs_coturn`，standalone 不引入该依赖。
