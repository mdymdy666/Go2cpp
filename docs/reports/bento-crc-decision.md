# bento S3 帧编解码 2.688× 决策文档：保留强制 CRC32（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 问题来源：A3 bento S3「帧编解码 vs protobuf」encode **2.688×** / decode **2.543×**，
> 未达 1.1× 门禁；根因初判为强制 CRC32（`ComputeFrameChecksum`）。
> 决策者：接管 agent；基线 HEAD `6df5f04`。数据来源：`a3-bento-bench.md` §4.3/§6
> + 本轮新增的 zlib 实测（§2）。

## 1. 事实（不编数字）

**S3 5 轮中位（a3-bento-bench.md §4.3，绑核 -c 3、同窗口、每轮 5,000,000 次，1 KB 载荷）**

| 轮 | bento encode ns | bento decode ns | protobuf encode ns | protobuf decode ns |
|---|---|---|---|---|
| 1–5 中位 | **67.70** | **63.38** | **25.18** | **24.92** |
| 5 轮 CV | 0.819% | 1.147% | — | — |
| 比值 | **2.688×** | **2.543×** | — | — |

**指令数（callgrind，必须注明口径）**：`ComputeFrameChecksum` **698.0 Ir/次**，
占 encode 77.6% / decode 90.6%；bento encode 900.0 Ir、decode 770.0 Ir；
protobuf 501 / 411 Ir。**注意**：callgrind 模拟 CPU 不报告 PCLMUL，
Ir 反映的是 slicing-by-8 **软件回退路径**，不能当作真机硬件路径的指令数。

**真机 CRC 成本**：encode 67.70 − 25.18 = **42.5 ns**（含 20B 头写入、checksum
写入与一次额外 Update 分派）；decode 63.38 − 24.92 = **38.5 ns**。

## 2. 本轮新增工业对照：zlib crc32（1 KB）

为判断「42.5 ns 的 CRC 是不是实现异常慢」，用 zlib 的 `crc32()`（工业界最常用
的 CRC-32 实现）做同负载对照：

```
g++ -O3 -o /tmp/crc_bench /tmp/crc_bench.cpp -lz
taskset -c 3 /tmp/crc_bench     # 1 KB 缓冲，每轮 5,000,000 次
round 1: 263.94 ns   round 2: 265.09 ns   round 3: 259.10 ns
round 4: 263.07 ns   round 5: 265.36 ns
```

**zlib `crc32` 1 KB = 263.0 ns（5 轮 259.1–265.4，CV 1.1%）**。
bento 的 CRC 成本（42.5 ns）约为 zlib 的 **1/6**——说明 bento 的 PCLMULQDQ
折叠路径已经是工业级（zlib 该构建走的是软件 slicing-by-8），**不是实现缺陷**。

## 3. 公平口径（三种对比，缺一不可）

| 口径 | encode | 说明 |
|---|---|---|
| **bento（含 CRC32）** | 67.7 ns | 本实现：完整性校验始终开启 |
| protobuf（无校验） | 25.2 ns | 官方对照：**不做**载荷完整性校验 |
| protobuf + zlib crc32 | 25.2 + 263.0 = **288.2 ns** | 同等完整性要求下的「工业方案」 |
| protobuf + 42.5 ns 级 CRC（假设） | ≈ 67.7 ns | 与 bento 同量级 |

结论：**2.688× 是「含校验 vs 无校验」的口径差**，不是同功能实现的速度差；
在同等完整性约束下，bento 的方案反而比「protobuf + zlib CRC」快约 **4.3×**。

## 4. 决策：**保留强制 CRC32**（不取消）

理由（按优先级）：

1. **正确性/完整性契约**：帧头 20B + 载荷的损坏检测是数据面契约；`Decode` 对
   checksum 不匹配返回 `kChecksumMismatch`，是 bento/session/omni 共用的唯一
   完整性闸门。bento 底层 UDP 校验和可被关闭/伪造，不能替代应用层校验。
2. **协议兼容**：`checksum` 是 20B 帧头内的固定字段，取消会改变线上格式；
   所有使用 `net::Frame` 的模块（bento Link / session / omni / 测试基准）都要
   同步改，收益（基准分数）远小于风险。
3. **成本已优于工业对照**：42.5 ns/1 KB ≈ **24 GB/s**，是 zlib 的 6 倍；继续
   压 CRC 的边际收益小于「取消校验」带来的正确性损失。
4. **没有免费午餐**：protobuf 的 25 ns 是「不校验」的价格；若把 CRC 成本计入
   protobuf 方案，两者同量级。

## 5. 后续可选优化（P3，不阻塞收尾）

1. **可选快速路径**：新增 `EncodeIntoUnchecked` / `DecodeViewUnchecked`（或
   `FrameOptions{checksum=false}`），仅供**已由传输层认证**的场景（DTLS/SRTP、
   TLS 之下的隧道）使用；默认仍强制校验。需协议协商或配置开关，禁止默认关闭。
2. **两段 CRC 合并分派**：`ComputeFrameChecksum` 现在分两次 `Crc32::Update`
   （头 16B + 载荷），可提供一个内部多段接口只做一次 CPUID 分派与一次收尾，
   预计省 5–15 ns（需重新跑 S3 5 轮验证）。
3. **基准口径修正**：`a3-bento-bench.md` 的 S3 行应标注「含 CRC32」；callgrind
   Ir 行标注「软件回退路径」，避免把 698 Ir 当作真机成本。

## 6. 判定

- **S3 不达标但理由明确**：口径差异（含校验 vs 无校验），非实现缺陷；
- **A3 bento 门禁**：S1 HTTP 1KB **1.0158× ✅**；S2 WS **无对照物**（如实标注）；
  S3 记录为「含校验口径，2.688×，解释见本文」；
- **不取消 CRC32**；后续优化列为 P3，不阻塞大任务 1/2 收尾。

## 7. Example（最小可跑用法，来自已通过测试的生产 API）

以下片段摘自 `tests/bento/test_frame.cpp` 的 `TestEncodeInto` / `TestDecodeView`
（该测试在 Windows 第十八轮 122 个 exe 中 PASS），可直接照抄：

```cpp
#include "go2cpp/bento/net/frame.hpp"
using go2cpp::bento::net::Frame;
using go2cpp::bento::net::FrameView;
using go2cpp::bento::net::FrameStatus;
using go2cpp::bento::net::EncodeInto;
using go2cpp::bento::net::DecodeView;

Frame frame;
frame.type = 0x2222;
frame.flags = 0x00ff;
frame.payload.assign(kBentoPayload, kBentoPayload + sizeof(kBentoPayload));  // 任意字节

// 编码：调用方缓冲，零堆分配；容量不足/非法帧返回 false（written 不写）。
std::vector<std::uint8_t> wire(go2cpp::bento::net::kMaxEncodedFrameBytes);
std::size_t written = 0;
if (!EncodeInto(frame, wire.data(), wire.size(), &written)) {
    return;  // 帧不可能合法上线
}

// 解码：零拷贝视图；CRC 不匹配返回 kChecksumMismatch。
FrameView view;
std::size_t consumed = 0;
if (DecodeView(wire.data(), written, &view, &consumed) != FrameStatus::kOk) {
    return;  // 头/CRC/长度任一失败
}
// view.payload / view.size() 在 wire 生命周期内有效。
```

> 该示例只用生产 API，不依赖测试辅助函数；`EncodeInto` 的失败语义（返回 false
> 且不写 `written`）与 `DecodeView` 的零拷贝生命周期约束见 `frame.hpp:195-235`。
