# frame-standalone 九阶段同步报告（2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 结论
主仓 `frame` 九阶段改动（HEAD `dfaf577`，`feat/isolated`）已同步到 frame-standalone。ctest 4/4、
2,046,242 checks / 0 failures、3 示例 rc=0；`SplitFrames` 中位 **12.55 ns**（主仓 12.81 ns 同量级）。

## 同步内容
| 文件 | 变更 | 说明 |
|---|---|---|
| `include/frame/frame_codec.hpp` | +124 | `FrameHeader`/`FrameView`/`ParseFrameHeader`/`SplitFrames`/`VerifyFrame`/`EncodeInto` |
| `src/frame/frame_codec.cpp` | 净 +235 | `SetFreeError`、三个自由函数、`EncodeInto`；`Encode` 改为复用它 |
| `tests/test_frame_extra.cpp` | +251 / +85 checks | 3 个新测试，436 → 521 checks |
| `bench/bench_frame_r12.cpp` | 新增 211 | 视图 vs 拷贝 vs `EncodeInto` + RESP/Kafka 对照 |
| `CMakeLists.txt` | +9 | `FRAME_BUILD_BENCH=ON` 下新增 `frame_bench_r12`（`-msse4.2`） |

保留差异：命名空间 `g2cframe`、include `frame/`、内置 256 项查表 CRC。`go2cpp::` 残留 0。

## 验证（干净 build，GCC 13.3.0，Release）
```bash
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DFRAME_BUILD_TESTS=ON -DFRAME_BUILD_EXAMPLES=ON
cmake --build build -j4 && ctest --test-dir build --output-on-failure
```
- ctest **4/4 passed**（0.72 s）；frame_codec **2,046,242 checks / 0 failures**；
  frame_extra **521 / 0**（同步前 436）；示例 `encode_decode`/`stream_framing`/`error_recovery` **3/3 rc=0**。

## 性能（`frame_bench_r12`，1e6 迭代，272 B 线上，3 轮）
- `SplitFrames`：12.55 / 12.38 / 12.56 → 中位 **12.55 ns**（主仓 12.81）。
- `split+VerifyFrame` 397–404 ns、`Encode` 389–416 ns：与主仓 37/35 ns **不同口径**——
  standalone 保留 256 项查表 CRC，主仓已换 slicing-by-8；CRC 不在九阶段范围。

## 变异 / 残留
- `len - pos <` → `<=`：FAIL 762/763/769 + SIGSEGV；还原后 521/0 PASSED。
- 临时脚本已删；无后台进程；`build/` 为验证产物。

## 未做 / 风险 / 下一步
- 未做：不替换 standalone CRC 实现；旧 `bench_frame.cpp` 未合并。
- 风险：低——仅新增 API 与 bench 目标，旧 `Feed`/`Encode` 行为不变（字节一致由 `TestEncodeInto` 断言）。
- 下一步：若统一 CRC 口径，把 `detail/crc32_ieee.hpp` 换 slicing-by-8 并重跑上述 bench 三行。
