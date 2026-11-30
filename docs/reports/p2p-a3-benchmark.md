# p2p 模块 A3 性能基准报告（2026-11-12）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2）
- **基准构建时 HEAD**：`273c7dc`；运行期间仓库前进到 `459c281`（只改 `src/logging/log.cpp`）。
  `git diff --stat 273c7dc 459c281 -- src/p2p include/go2cpp/p2p tests/p2p` 为空，p2p 代码未变。
- **构建**：独立目录 `.build-a3-p2p`，`-DCMAKE_BUILD_TYPE=Release`（`-O3 -DNDEBUG`），默认共享库配置
- **对象**：`go2cpp_p2p_cross_test`（`tests/p2p/test_p2p_cross.cpp` + `tests/p2p/a2_p2p_stress.hpp`）
- **范围**：只跑基准与测量，**未改动任何实现或测试代码**

## 0. 结论（A3 判定）

| A3 项 | 标准 | 实测 | 判定 |
|---|---|---|---|
| 基线正确性 | 1,034,171 checks / 0 | **checks=1,034,171 failures=0 skips=0** | **达标** |
| 样本窗口 | 0.1–1 s | STUN 单轮 **169.7–193.2 ms**（10 轮） | **达标** |
| 5 轮中位 | 记录 | **855.5 ns/op**（批 A）；866.0（批 B）；合并 10 轮 864.25 | 已记录 |
| 跨轮 CV | < 5% | 批 A **5.26%**（总体）/ 5.88%（样本）；批 B 4.75% / 5.31%；合并 **5.01%** / 5.28% | **边缘未达标**（批 A 超 0.26pp） |
| RSS | 记录 | **5,756 KB ≈ 5.62 MiB** | 已记录 |
| 指令数 | 记录 | **66,429**（`libgo2cpp_p2p.a`，14 个 TU） | 已记录 |
| 耗时 ≤ 工业实现 ×1.1 | ≤ 1.1× | **无同口径工业数据** | **无法判定**（原因见 §6） |

**一句话**：STUN 编解码 20 万条完整往返 **≈0.86 µs/条**，基线 103 万 checks 全过；
CV 在 5% 门槛边缘（主批次 5.26% 略超、复核批 4.75% 达标、合并 5.01%），受 WSL2 无法锁频影响；
工业对比因环境无 libnice / pjnath 无法取得，如实记为未判定。

## 1. 环境

| 项 | 值 |
|---|---|
| CPU | AMD Ryzen 9 8945HX（12 vCPU，L3 32 MiB） |
| 内核 | 6.6.87.2-microsoft-standard-WSL2 |
| 内存 | 19 GiB（available 18 GiB） |
| 负载 | load average 0.23–0.51（12 核，低负载） |
| 绑核 | `taskset -c 2` |
| 频率控制 | 无 `cpufreq`（WSL2），**无法锁频** |
| 编译器 | 系统 g++，CMake Release |

## 2. 命令（可复现）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
cmake -B .build-a3-p2p -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-p2p --target go2cpp_p2p_cross_test -j8

# 基线：1,034,171 checks / 0（单次全量运行约 20.3 s）
./.build-a3-p2p/go2cpp_p2p_cross_test

# 主基准：5 轮，STUN 20 万条在每轮开头
for i in 1 2 3 4 5; do
  taskset -c 2 ./.build-a3-p2p/go2cpp_p2p_cross_test > /tmp/a3-bench-$i.log 2>&1
  grep "STUN 结果" /tmp/a3-bench-$i.log
done

# 峰值 RSS
/usr/bin/time -v taskset -c 2 ./.build-a3-p2p/go2cpp_p2p_cross_test \
  > /tmp/a3-rss.log 2> /tmp/a3-time.log
grep "Maximum resident" /tmp/a3-time.log

# 指令数：默认共享构建不产 .a，需静态重配（发生在所有计时之后）
cmake -B .build-a3-p2p -DBUILD_SHARED_LIBS=OFF -DGO2CPP_BUILD_HOOK=OFF -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-p2p --target go2cpp_p2p -j8
objdump -d .build-a3-p2p/libgo2cpp_p2p.a | grep -c '^ '
```

> 静态重配后 `.so` 与测试二进制仍在（mtime 15:08，计时全程使用同一文件），
> 指令数统计不会改变前面测得的基准结果。

## 3. 基准场景与样本窗口

`tests/p2p/a2_p2p_stress.hpp:220 StressStunCodec`：20 万条随机 STUN 消息
（method 0–4095、4 种 class、2–9 个属性，覆盖 XOR-MAPPED / MAPPED / SOFTWARE /
DATA / LIFETIME / USERNAME / 未知属性，属性长度含 0/1/3/4/5/7/8/9 等 padding 边界）。
每条消息执行完整往返：

1. `SerializeStunMessage`；
2. owning `ParseStunMessage` + 字段逐项比对；
3. 再序列化并与原始线格式**逐字节比对**（padding 归一化不变量）；
4. 零拷贝 `ParseStunMessageView` + 属性逐项比对；
5. 每 4096 条追加 49 组手工边界用例（值恰到末尾、零长度尾属性、length 与实长不一致必须拒绝）。

单轮窗口 **169.7–193.2 ms**，全部落在 0.1–1 s 内。

## 4. 5 轮原始值（ns/op）

每轮 200,000 条，`ns/op = 耗时(ms) × 5`。

### 批 A（主批次，任务指定 5 轮）

| 轮 | 耗时 ms | 万条/s | ns/op |
|---|---|---|---|
| #1 | 169.9 | 117.74 | 849.5 |
| #2 | 169.7 | 117.87 | 848.5 |
| #3 | 190.3 | 105.07 | 951.5 |
| #4 | 188.2 | 106.28 | 941.0 |
| #5 | 171.1 | 116.91 | 855.5 |
| **中位** | **171.1** | **116.91** | **855.5** |
| 均值 / CV | 177.8 / 5.26% | 112.77 / 5.26% | 889.2 / **5.26%（总体）** |

### 批 B（复核批次，同命令再跑 5 轮）

| 轮 | 耗时 ms | 万条/s | ns/op |
|---|---|---|---|
| #1 | 180.6 | 110.73 | 903.0 |
| #2 | 173.2 | 115.47 | 866.0 |
| #3 | 193.2 | 103.54 | 966.0 |
| #4 | 169.9 | 117.75 | 849.5 |
| #5 | 172.5 | 115.93 | 862.5 |
| **中位** | **173.2** | **115.47** | **866.0** |
| 均值 / CV | 177.9 / 4.75% | 112.68 / 4.75% | 889.4 / **4.75%（总体）** |

- CV 口径：**总体标准差 / 均值**（与 `kv-a3-benchmark.md` 一致）；样本标准差口径批 A 为 5.88%、批 B 为 5.31%。
- 合并 10 轮：中位 **864.25 ns/op**，均值 889.3 ns/op，CV **5.01%（总体）/ 5.28%（样本）**。
- 批 A 的 #3/#4 两轮偏慢（190.3 / 188.2 ms），呈双峰；批 B 同样有一轮 193.2 ms，说明是 WSL2 调度/频率抖动，不是单次偶发。

## 5. 峰值 RSS 与指令数

### 5.1 RSS

`/usr/bin/time -v`（全场景测试进程，22.98 s wall，CPU 11%）：

| 指标 | 值 |
|---|---|
| Maximum resident set size | **5,756 KB ≈ 5.62 MiB** |
| User / System time | 2.63 s / 0.06 s |

该值是**整个 `go2cpp_p2p_cross_test` 全场景**（STUN + Candidate + 随机输入 + 4 个网络场景）的峰值，
不是 STUN 单独占用；STUN 为流式处理，20 万条消息不驻留。

### 5.2 指令数

| 对象 | `grep -c '^ '` 行数 | 说明 |
|---|---|---|
| `libgo2cpp_p2p.a` | **66,429** | 静态库，14 个 TU，209 个导出函数，3,180 条 call |
| `libgo2cpp_p2p.so` | 67,232 | 共享构建（默认），含 PLT/动态桩 |
| `go2cpp_p2p_cross_test` | 31,391 | 测试二进制本身（p2p 在动态库中） |

## 6. 工业对比（未取得，如实记录）

- `pkg-config --exists libnice` → 不存在；
- `/usr/include` 无 `stun*` / `nice*` / `pj*` 头文件；
- `dpkg -l` 无 libnice / pjnath / stun 相关包。

本机是 WSL2，安装 libnice 或 pjnath 需要网络 + sudo；且同口径对比还需把工业库的 STUN 解析
接到**相同的 20 万条随机消息生成器**上，属于额外开发/集成工作，超出本任务
「只跑基准与写报告、不改实现」的约束。因此：

> **「耗时 ≤ 工业实现 ×1.1」本次无法判定**，不伪造对比数字。

## 7. 未达标项与后续

1. **CV 边缘未达标**：主批次批 A CV 5.26%（总体）/ 5.88%（样本）> 5%；复核批 B 4.75% 达标，
   合并 10 轮 5.01% 仍略超。原因是 WSL2 无 `cpufreq` 无法锁频，且 STUN 是每轮第一个用例，
   受进程启动、页缓存与调度抖动影响。
   后续：把 STUN 基准拆成可单独运行的稳定入口（改测试代码，超出本次范围），或固定更多轮次取中位。
2. **工业对比缺失**：需在允许安装依赖的窗口补 libnice / pjnath 的同口径基准，
   才能给出 ≤1.1× 判定。
3. **轮内分布缺失**：当前每轮只有一个聚合耗时，无法给 p50/p99；如需分位数需改基准为逐条计时
   （超出本次范围）。

## 8. 可复现性说明

- 基线：`checks=1034171 failures=0 skips=0`（`/tmp/a3-baseline.log`）。
- 5 轮明细：`/tmp/a3-bench-1..5.log`、复核 `/tmp/a3-bench2-1..5.log`（临时文件，重启即失，按 §2 命令可重跑）。
- 所有计时均 `taskset -c 2`；静态库重配在所有运行之后，避免影响计时。
