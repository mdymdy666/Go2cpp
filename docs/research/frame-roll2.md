# frame 模块 · 二次滚动（九阶段 ③）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，`feat/isolated`，HEAD `cd1dbb3`，2026-11-29。
> 输入：`docs/research/frame-gap.md`（G-1..G-7）+ 工业调研；输出：本轮开发范围与 backlog。

## 3. 二次滚动：修正旧盘点 6 处

1. **「public API 17 项 100% 覆盖」只覆盖旧面**：17 项全是「编码/重组/诊断」，G-1/G-2/G-3 三个架构入口为 0
   （`frame_codec.hpp` 无任何 `FrameView`/`Split`/`EncodeInto` 符号）——覆盖率数字不能证明架构完整。
2. **旧性能 84.09/90.91 ns 是 `Encode`→`Feed` 往返**（`docs/reports/t3/module/frame.md` §3），含每帧
   `vector` 分配 + payload 拷贝，**不是纯解析延迟**；本轮新增视图路径后必须分开报「拷贝路径 / 视图路径」。
3. **旧 audit F-4（got/want 颠倒）仍在**：`frame_codec.cpp:345-351` 未修，旧报告 §8.2 标 P3 但没人动；
   本轮如实保留，不以「已记录」冒充「已修」。
4. **旧矩阵 b-phase 「④ 混合+变异未做（降级）」已过时**：B5 2026-11-28 @`f16e4dd` 已补混合用例 + 变异红绿，
   但只写在矩阵备注里、模块报告无 L6 小节 → 本轮补报告级证据。
5. **`error_bridge.hpp` 的「唯一入口」表述错误**：真实生产消费者 `src/rpc/client.cpp:145`、
   `src/rpc/server.cpp:36`、`include/go2cpp/tunnel/mux.hpp:108` 全部直接用 `frame::Error`，桥接层仍零生产引用。
6. **旧 L2「1e6 帧」口径不明**：`test_frame_codec.cpp` 的 2,046,242 checks 是一次含 10 万随机帧的聚合运行，
   不是独立 1e6 迭代基准；本轮用独立 1e6 循环（`bench/frame/bench_frame_r12.cpp`）给出 ns/帧。

## 4. 本轮滚动结论（进入 ④）

- 开发范围：**G-1 + G-2 合并为「零拷贝视图读路径」（commit A）**；**G-3「零分配编码路径」（commit B）**；
  测试与 bench 单独 commit（C）。
- 不碰：`FrameSpec` 字段布局（G-4/G-5 需协议设计）、`error_bridge.hpp`、`src/rpc/**`、`src/tunnel/**`。
- 验收：新 API 全部有直接断言；旧 2,046,242 checks 仍绿；L6 变异在 `SplitFrames` 上做（改 length 边界 → 红 → 还原绿）。
- backlog：G-4（CRC 策略位）、G-5（扩展区 TLV）、G-6（F-1/F-4 修复）、G-7 的 18 类表与 ≥2 库×5 维细项。
