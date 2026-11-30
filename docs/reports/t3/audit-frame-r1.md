# frame D 阶段审查 r1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。范围：`src/frame/frame_codec.cpp`（369 行）+ `include/go2cpp/frame/{frame_codec,error_bridge}.hpp`（554 行）。
> 方法：通读 Encode/Feed/FeedImpl/ExtractFrame；cppcheck 0 命中；运行两个既有二进制。

## 发现清单

| ID | file:line | 缺陷 | 影响 | P |
|---|---|---|---|---|
| F-1 | `src/frame/frame_codec.cpp:321-333` | 长度字段被篡改后先按**新长度**等数据，CRC 收齐才校验；length 变大表现为半包而非立即报错 | 接收端缓冲按 `max_payload` 放大，吞掉后续帧字节；`frame_codec.hpp:28-29` 表述过强 | P2 |
| F-2 | `src/frame/frame_codec.cpp:153-158`、`:209-216` | `Encode`/`Feed` 只 `catch (std::bad_alloc)`；`out->resize(total)` 在 `total > max_size()` 时抛 `std::length_error` 会**逃逸** | 32 位/受限分配器 + `max_payload=INT_MAX` 时异常穿透（历史 F-2 仍未修） | P2 |
| F-3 | `src/frame/frame_codec.cpp:255` | `frame_bytes - m_buffer.size()` 依赖「缓冲不超过一帧」的隐含不变量，无防御 | 当前不可触发；未来预读多帧会下溢成极大 `take` | P3 |
| F-4 | `src/frame/frame_codec.cpp:345-351` | 错误文本 got/want 颠倒：`want=线上值`、`got=本地计算值`，却打印 `"got 0x{got}, want 0x{want}"` | 排障误判篡改方向 | P3 |
| F-5 | `include/go2cpp/frame/error_bridge.hpp:1-174` | 174 行桥接层生产零引用，仅 `tests/frame/test_frame_codec.cpp` 使用 | 未验证的 API 面 | P2（设计债） |
| F-6 | `frame_codec.hpp:293`、`frame_codec.cpp:119` | 构造不校验 spec，非法配置延迟到首次 Encode/Feed | 配置错误上线才暴露 | P3 |
| F-7 | `frame_codec.hpp:195/204-207` | `max_payload` 无业务硬上限，可配 `INT_MAX` | 单连接缓冲上限放大 | P3 |

## 正面/动态

- 长度上界：编码前 `payload <= max_payload(int)`（`:143-151`），解码提升 `uint64` 比较（`:321-323`）；`frame_bytes` 上界 0x80000FFC < 2^32。
- CRC 覆盖 header+payload（`:179-182`/`:346`），扩展帧头参与校验（`:171-175`）。
- 动态：`go2cpp_frame_codec_test` → `checks=117792 failures=0`，4.08 Mframes/s；`go2cpp_frame_extra_test` → `checks=395 failures=0`。

## 结论

**P0=0，P1=0，P2=3（F-1/F-2/F-5），P3=4**。F-2 是唯一可导致异常逃逸的路径，建议优先补 `length_error` 捕获。
