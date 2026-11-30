# 补充测试：json vs simdjson 同口径实测（2026-11-18）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 用户要求「在之前的优化过程中接近 simdjson，现在尝试补充测试」。本文给出**同机同口径**
> 对照结果——结论是：**实测不支持「接近/超越」**，差距 2.1–4.8×（DOM 模式）。

## 1. 方法

- **被测**：go2cpp `json::Parser{}.Parse(text, Document&, ErrorPtr&)`（Document 扁平池 DOM）；
  simdjson **3.6.4**（Ubuntu noble `libsimdjson-dev`，`apt-get download` 免 sudo 解包到 /tmp），
  `simdjson::dom::parser::parse`（DOM/tape）。
- **同一份文本**：small = 5 字段 77 B；medium = 200 元素数组 10.5 KB；large = 20000 元素 1.09 MB。
- **口径**：每模式 5 轮，`taskset -c 3`，取每轮 ns/op 的 **best**；编译 `g++ 13.3.0 -O2 -DNDEBUG`；
  基准源码 `tests/bench/bench_json_vs_simdjson.cpp`（本次新增）。
- 环境：WSL2 / Ryzen 9 8945HX / load 约 1；未锁频（WSL2 无 cpufreq），故取 best 而非中位。

## 2. 结果（best ns/op）

| 文档 | go2cpp | simdjson 3.6.4 | 比值（go2cpp/simdjson） |
|---|---:|---:|---:|
| small 77 B（5 字段） | **131.16 ns** | **61.34 ns** | **2.14×**（慢） |
| medium 10.5 KB（200 元素） | 25,244.95 ns | 5,256.76 ns | **4.80×**（慢） |
| large 1.09 MB（20000 元素） | 1,156,975 ns | 565,180 ns | **2.05×**（慢） |

吞吐换算：large 下 go2cpp ≈ **0.94 GB/s**、simdjson ≈ **1.93 GB/s**；medium 下 go2cpp ≈ 0.42 GB/s、
simdjson ≈ 2.0 GB/s。

## 3. 结论（如实）

1. **「接近 simdjson」不成立**：三种尺寸全部落后 2.05–4.80×；
2. 与 **nlohmann DOM** 的 6.3× 提升（t1 报告 873→138 ns）是真实的，但**对照物变了**——
   simdjson 的 DOM 是 tape（无逐节点分配），我们 Document 仍是扁平池 + 逐字段写；
3. 之前 t1 报告里「simdjson ~100 ns」是**引用估算**（无本机实测），本次实测 small = 61.34 ns，
   估算偏保守但方向对；
4. 当前 `src/json/scan.cpp` 有 **AVX2 结构扫描**（运行时 dispatch + 标量回退），但 Parser 后续
   阶段（数字/字符串/对象构建）仍是标量——这是 medium（4.8×）差距的主因（数组元素多、分配多）。

## 4. 后续优化方向（如需继续追）

| 方向 | 预期收益 | 风险/成本 |
|---|---|---|
| 用 `ParseJsonView`（零拷贝视图）对比 simdjson `ondemand` | 口径更公平，可能把 small 差距缩到 ~1.5× | 只读路径可用，DOM 用户无收益 |
| Document 扁平池的批量 reserve/清零优化 | medium/large 分配开销 | 需改 `src/json`（M） |
| stage2 数字/字符串 SIMD（对标 simdjson） | 大文档吞吐 | L，且 WSL2 无锁频难验证 |

## 5. 复现

```bash
# 1) 免 sudo 取 simdjson
cd /tmp && mkdir -p simdjson_pkg && cd simdjson_pkg
apt-get download libsimdjson-dev && dpkg -x libsimdjson-dev_3.6.4-1_amd64.deb /tmp/simdjson-dev
# 2) 编译（注意 rpath 用绝对路径，避免 $PWD 被外层 shell 展开成 E: 盘路径）
cd /UserData/CodexWorkSpace/Go2cpp
g++ -std=c++17 -O2 -DNDEBUG -Iinclude -I/tmp/simdjson-dev/usr/include \
  tests/bench/bench_json_vs_simdjson.cpp -o /tmp/bench_json_vs_simdjson \
  -L.build-p204 -lgo2cpp_json -lgo2cpp_hash -lgo2cpp_error -lgo2cpp_platform -lgo2cpp_os \
  /tmp/simdjson-dev/usr/lib/x86_64-linux-gnu/libsimdjson_static.a -pthread
# 3) 运行
LD_LIBRARY_PATH=/UserData/CodexWorkSpace/Go2cpp/.build-p204 taskset -c 3 /tmp/bench_json_vs_simdjson --small
```

**诚实标注**：未锁频（WSL2 限制）、只比 DOM 模式、未比 ondemand/ParseJsonView；模拟结果不可外推
到生产环境绝对值，但**同机同窗口比值**可信。

## 6. 追加实验（2026-11-18 下午）：差异来源与优化尝试

### 6.1 Document 复用（Clear）——medium 提升 2.63×

`Document` 支持 `Clear()` 保留容量；同一 `Document` 反复 Parse 时：

| 文档 | 每次新建 Document | 复用（Clear） | 提升 | simdjson |
|---|---:|---:|---:|---:|
| small 77 B | 131.16 | 131.84 | 0%（内联 arena，无分配） | 60.40 |
| medium 10.5 KB | 25,244.95 | **9,610.12** | **2.63×** | 4,979.09 |
| large 1.09 MB | 1,156,975 | **990,080** | 1.17× | 526,278 |

结论：**小文档每次新建 Document 无额外成本**（内联 arena）；中/大文档复用可省掉池分配，
medium 提升 2.63×（差距从 4.80× 缩到 1.93×）。

### 6.2 关键发现：全标量对象比 simdjson **快 1.12×**（解释历史「接近」结论）

`Parser` 有一条「平铺对象快路径」（`TryParseFlatObjectBody`），只接受**成员值全为标量**的对象。
本 bench 的 small 文档含 `tags` 数组，命中不了快路径；换成全标量对象（`--flat`）：

| 文档 | go2cpp | simdjson | 比值 |
|---|---:|---:|---:|
| `--small`（含 tags 数组） | 129.64 | 62.27 | 慢 2.08× |
| `--flat`（4 字段全标量，56 B） | **45.45** | 50.90 | **快 1.12×（go2cpp 胜）** |

**历史「接近 simdjson」的结论来自全标量对象场景，成立且实测更快**；含数组对象则因快路径不
支持数组回退到通用状态机，慢 2.08×。这解释了 t1 报告（138 ns）与本次实测（61 ns simdjson）
之间看似矛盾的来源——**口径不同**。

### 6.3 优化尝试：给快路径加「标量数组」支持（**已回滚，未合并**）

在 `TryParseFlatObjectBody` 的 `switch` 里加 `case '['`（标量数组解析，复用 element scratch）：

- 收益（实验数据）：small 129.64 → **122.60（-5.4%）**、medium 9,610 → 8,958（-6.8%）、
  large 990,080 → 944,951（-4.6%）；
- **回归**：`{"a":[1,],"b":2}` 的尾逗号被快路径接受，`go2cpp_json_test_json_parser` 报
  `CHECK failed test_json_parser.cpp:2042/2044/2046`（3 断言，kTrailingComma 语义丢失）；
- 修复尾逗号（`after_comma` 标志）后测试仍失败，根因未定位到可接受程度 → **按「不留半成品」
  原则 `git checkout` 回滚 `parser.hpp`**，json 测试恢复 **19/19 全过**。

**结论**：优化方向正确（数组快路径确有 5–7% 收益），但需要正确的尾逗号/错误位置语义；
建议后续单独一轮做（含错误路径单测先行：尾逗号、缺逗号、空数组、嵌套回退四类）。
