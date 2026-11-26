# `json` 性能对标详表（5 轮 + CV，2026-11-10）

> ## ⏱ 时效说明（2026-11-26 复核，HEAD `962bd98`）
>
> **本文件全部数字来自 2026-11-10 / HEAD `255f34b`，属历史数据，不作 HEAD 结论。**
>
> - **不可复现原表**，三条独立原因：
>   1. **实现已重构**：`255f34b..HEAD` 共 **1106 个 commit**；`deb5061`（2026-11-10）「删除旧 `Json` DOM 树（1193 行），全项目迁到 `json/` 新实现」后 `tools/json.hpp` 已不存在，json 目录在 11-20/11-23/11-24 仍有改动——原表测的不是 HEAD 的代码。
>   2. **脚手架/输入已丢失**：原表依赖 `/tmp/ref`（五个实现的独立对照程序）与 `gen_input.py` 生成的 `input.json`（1,004,890 B）；§11 自述该目录采集后被外部进程删除，本机已无 `input.json`，Go/nlohmann/RapidJSON 三列无从重跑。
>   3. **仓库内只有一格对照**：`tests/bench/bench_json_vs_simdjson.cpp` 仅 go2cpp vs simdjson，且 `--large` 生成 `MakeArray(20000)`（1,088,891 B 扁平数组），与文档 `{meta, records:4000}` 嵌套结构不同；simdjson 侧只 `parse` 不遍历（文档 §3 第 2 条要求遍历全部节点），口径亦不同。
> - **2026-11-26 实测（量级参照，不替换 §4/§5）**：独立 `.build-jsonperf`（Release；`go2cpp_json` 于 17:36 从 HEAD `962bd98` 构建），`taskset -c 2`，3 个独立进程 × 每进程 5 轮（预热 3 轮、0.5 s/轮），loadavg 1.56–1.71（**非空载**）。go2cpp 中位 **1.049 / 1.054 / 1.071 ms**（轮间 CV **2.81% / 1.09% / 3.19%**），simdjson **0.589 / 0.570 / 0.555 ms**（CV **1.94% / 1.52% / 2.89%**）；`ratio_median = ours/ref` **1.82 / 1.85 / 1.89**，即本项目慢约 **1.85×**（折合文档口径 ≈ **0.54×**）。与文档 1 MB `0.09×`（慢 11.1×）**差约一个数量级**；差异来自输入结构、遍历口径与代码版本，**不能据此判定回归或改进**。
> - **依赖状态（本机实测，无需新增安装）**：`nlohmann/json 3.11.3-1`（`/usr/include/nlohmann`，apt 已装）、`RapidJSON 1.1.0`（`/usr/include/rapidjson`，apt 已装）、`simdjson 3.6.4` 头/库在 `.build-p0-bench/simdjson-prefix/usr/{include,lib/x86_64-linux-gnu}`（Ubuntu deb 解包，非系统安装）；`third_party/` **无** vendored JSON 库。
> - **复核命令（可复跑）**：
>   ```bash
>   cmake -B .build-jsonperf -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=ON \
>     -DGO2CPP_BUILD_TESTS=OFF -DGO2CPP_BUILD_HOOK=OFF -DGO2CPP_MODULE_JSON=ON
>   cmake --build .build-jsonperf --target go2cpp_json go2cpp_error -j8
>   g++ -std=c++17 -O2 -DNDEBUG -I include -I .build-p0-bench/simdjson-prefix/usr/include \
>     tests/bench/bench_json_vs_simdjson.cpp -o .build-jsonperf/bench_json_vs_simdjson \
>     -L.build-jsonperf -lgo2cpp_json -Wl,-rpath,$PWD/.build-jsonperf \
>     -L.build-p0-bench/simdjson-prefix/usr/lib/x86_64-linux-gnu -lsimdjson -pthread
>   taskset -c 2 ./.build-jsonperf/bench_json_vs_simdjson --large   # x3 独立进程
>   ```
>   **完整复现原表**还需按 §11 重建 `/tmp/ref`（Go 1.27.1 + nlohmann 3.11.3 + RapidJSON 1.1.0 + simdjson 3.6.4 + `gen_input.py` seed 20261110 生成 `input.json`），再跑四列对照；在此之前 §4/§5 仅作历史标注。

---


> **一句话结论**：**本项目没有「退化」**；对 **Go 标准库**两个方向都更快（1 MB：解析 2.69×、
> 序列化 1.10×），对 **nlohmann** 解析更快（1.39×）、序列化慢（1 MB 0.52×），
> 对 **RapidJSON / simdjson** 解析与序列化都落后（0.34× / 0.09× / 0.34×）。
> 根因是**架构选择**（DOM 树 vs 紧凑值 vs SIMD），不是 bug。
>
> **版本说明**：本文件替换 commit `5841b07` 的**单次粗测**版本。
> 那个版本的 §0（两个基准输入差 1000 倍）、§2（DOM/紧凑值/SIMD 根因）、
> §4（优化方向 5 条）**原文保留**；§1 的数据升级为 **5 轮 + CV + Go 1.27.1**，
> 单次值在 §10 标明「已被替换」，不再引用。

---

## 0. ⚠️ 一个必须先说清的坑：**两个基准的输入差 1000 倍**

| 基准 | 输入 | 本项目 parse | 说明 |
|---|---|---:|---|
| `tests/bench/perf_uncovered/bench_json.cpp` | **78 B**（5 字段小对象） | **633.02 ns**（`linux.md`） | **日常回归用**，测的是「小文档」 |
| `/tmp/ref/bench_go2cpp.cpp` | **1 MB**（`input.json` 1004890 B） | **7,462,042 ns（7.46 ms）** | **对标工业库用**，测的是「大文档」 |

**这两个数不能放一张表比**——比了就会得出「633 ns vs RapidJSON 179 ns = 我们慢 3.5×」的
**错误结论**，因为 RapidJSON 的 179 ns 也是**小输入**。**同输入才有可比性**。

> **本版的做法**：两套输入**分别成表**（§4 小对象 / §5 1 MB），
> 每套表里所有实现吃**同一个文件**，倍率只在同一张表内算。

---

## 1. 环境与版本

| 项 | 值 | 采集命令 |
|---|---|---|
| 内核 | `6.6.87.2-microsoft-standard-WSL2` | `uname -r` |
| CPU | AMD Ryzen 9 8945HX（6 核 × 2 SMT = 12 逻辑核） | `lscpu` |
| 编译器 | `g++ 13.3.0`（Ubuntu 24.04.3） | `g++ --version` |
| Go | `go1.27.1 linux/amd64` | `go version` |
| 绑核 | `taskset -c 10` | — |
| 负载门禁 | 每轮开跑前 `load1 < 1.0`（不满足 `sleep 60` 重试） | `/proc/loadavg` |
| 仓库 | `HEAD 255f34b`（采集开始时）；`tools/json.hpp` 未改动 | `git rev-parse` |

| 实现 | 版本 | 获取方式 | 许可证 | 参与指标 |
|---|---|---|---|---|
| 本项目 go2cpp | `HEAD 255f34b` | `.build-perf/libgo2cpp_json.so`（`GO2CPP_OPT_FLAGS=-O2`） | 项目自身 | 解析 + 序列化 |
| Go `encoding/json` | `go1.27.1` | `/usr/local/go` | BSD-3-Clause | 解析 + 序列化 |
| nlohmann/json | `3.11.3` | `apt` 包 `nlohmann-json3-dev 3.11.3-1` | MIT | 解析 + 序列化 |
| RapidJSON | `1.1.0`（`1.1.0+dfsg2-7.2`） | `apt` 包 `rapidjson-dev` | MIT | 解析 + 序列化 |
| simdjson | `3.6.4` | `apt-get download libsimdjson-dev 3.6.4-1` + `dpkg-deb -x`（静态库） | Apache-2.0 | **只对比解析** |

**simdjson 获取方式（如实记录）**：WSL 内 GitHub DNS 不通；gitee 镜像 120 s 未克隆完
（apt 下载也只有 ~7.6 KB/s）；最终用 Ubuntu 官方 `libsimdjson-dev 3.6.4-1` 的 deb 解包
（headers + `libsimdjson_static.a`）。**不是 git HEAD**，版本与许可证可核验。

**编译参数（四个 C++ 实现完全一致）**：`g++ -O2 -std=c++20 -DNDEBUG`。
simdjson 静态库是 Debian `RelWithDebInfo`（`-O2 -g`）构建；Go 用 gc 默认优化（语言差异，记录在案）。

---

## 2. 输入数据（两套，各自喂给所有实现）

| 名称 | 大小 | 结构 |
|---|---:|---|
| `/tmp/ref/small.json` | **78 B** | `{"id":12345,"name":"go2cpp-bench","ok":true,"score":3.5,"tags":["a","b","c"]}`——与 `bench_json.cpp` 逐字节相同（由本项目 `dump()` 生成） |
| `/tmp/ref/input.json` | **1,004,890 B** | 顶层 `{meta, records}`，`records` 4000 条；每条含 int / double / bool / 字符串 / 4 层嵌套对象与数组；深度 ≤5；纯 ASCII，含 `\"` `\\` `\t` 转义 |

生成：`/tmp/ref/dump_small.cpp`（小对象）与 `/tmp/ref/gen_input.py`（Python，seed 20261110，
循环加记录直到 ≥1,000,000 B）。

---

## 3. 方法

1. **一次 op**：解析 = 把整份文件 parse 成 DOM；序列化 = 把**已解析的 DOM** dump 回字符串。
   四个 C++/Go 实现同流程。
2. **simdjson**：`dom::parser::parse` 后**递归遍历全部节点**（惰性 DOM，不遍历等于没解析）。
3. **单样本窗口**：C++ 自适应推到 **300 ms**（小对象）/ **900 ms**（1 MB）；
   Go `-benchtime=800ms` / `1s`。
4. **5 轮 = 5 个独立进程**（Go 为 5 次独立 `go test`）。
5. **绑核** `taskset -c 10`；**每轮前** `load1 < 1.0` 门禁。
6. **统计**：中位、样本 std（`n−1`）、`CV = std/mean`。
7. **脚手架**：`/tmp/ref/ref_bench.hpp`，先跑 1 次校准再外推到目标时长
   （仓库版从固定 `n0=20000` 外推，只适合 633 ns 输入；1 MB 会跑上百秒）。

---

## 4. 小对象结果（`small.json`，78 B）

**命令**：`REF_TARGET_MS=300 taskset -c 10 /tmp/ref/bin/bench_<impl> /tmp/ref/small.json`（×5 轮）

| 实现 | 指标 | 轮1 | 轮2 | 轮3 | 轮4 | 轮5 | 中位 | std | CV |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| go2cpp | 解析 | 652.4 | 635.6 | 636.5 | 654.4 | 695.5 | **652.4** | 24.3 | **3.71%** |
| go2cpp | 序列化 | 313.3 | 310.7 | 304.5 | 307.5 | 315.5 | **310.7** | 4.4 | **1.43%** |
| Go | 解析 | 1662.0 | 1694.0 | 1712.0 | 1660.0 | 1650.0 | **1662.0** | 26.2 | **1.56%** |
| Go | 序列化 | 1189.0 | 1155.0 | 1158.0 | 1145.0 | 1166.0 | **1158.0** | 16.6 | **1.42%** |
| nlohmann | 解析 | 811.5 | 757.5 | 761.8 | 759.1 | 746.1 | **759.1** | 25.5 | **3.32%** |
| nlohmann | 序列化 | 238.3 | 242.3 | 246.7 | 241.5 | 244.3 | **242.3** | 3.1 | **1.30%** |
| RapidJSON | 解析 | 178.6 | 178.4 | 179.0 | 176.7 | 184.9 | **178.6** | 3.1 | **1.74%** |
| RapidJSON | 序列化 | 146.9 | 145.8 | 144.4 | 144.4 | 147.0 | **145.8** | 1.3 | **0.88%** |
| simdjson | 解析 | 75.9 | 69.6 | 69.4 | 72.4 | 70.8 | **70.8** | 2.7 | **3.73%** |

**倍率（对标 ÷ 本项目，>1 = 本项目更快）**：

| 指标 | 本项目 | Go | nlohmann | RapidJSON | simdjson |
|---|---:|---:|---:|---:|---:|
| 解析 | 652.4 ns | 1,662.0 ns（**2.55× ✅**） | 759.1 ns（**1.16× ✅**） | 178.6 ns（**0.27× ❌**） | 70.8 ns（**0.11× ❌**） |
| 序列化 | 310.7 ns | 1,158.0 ns（**3.73× ✅**） | 242.3 ns（**0.78× ⚠️**） | 145.8 ns（**0.47× ❌**） | — |

**单样本窗口**：C++ 每轮 325–330 ms；Go 0.8 s。**CV 全部 < 5%**（最大 3.73%）。

### 4.1 与 `linux.md` 633 ns 基线的对照

| 指标 | `linux.md`（150 ms 样本） | 本版（300 ms 样本） | 差异 |
|---|---:|---:|---:|
| 本项目解析 | 633.02 ns | 652.41 ns | **+3.1%** |
| 本项目序列化 | 318.82 ns | 310.67 ns | **−2.6%** |

差异在两次的 CV（3.99% / 3.71%）量级内，属窗口噪声；判定用本版同窗口数据。

---

## 5. 1 MB 结果（`input.json`，1,004,890 B）

**命令**：`REF_TARGET_MS=900 taskset -c 10 /tmp/ref/bin/bench_<impl> /tmp/ref/input.json`（×5 轮）；
Go 用 `-benchtime=1s` 单独 5 轮（见 §9.2）。

| 实现 | 指标 | 轮1 | 轮2 | 轮3 | 轮4 | 轮5 | 中位 | std | CV |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|
| go2cpp | 解析 | 7,317,999 | 7,360,605 | 7,555,622 | 7,462,042 | 7,556,375 | **7,462,042** | 109,580 | **1.47%** |
| go2cpp | 序列化 | 4,280,290 | 4,511,765 | 4,515,848 | 4,419,951 | 4,422,839 | **4,422,839** | 95,683 | **2.16%** |
| Go | 解析 | 19,992,970 | 20,046,350 | 20,156,998 | 19,031,681 | 20,053,249 | **20,046,350** | 464,759 | **2.34%** |
| Go | 序列化 | 4,856,872 | 4,776,007 | 5,505,129 | 4,959,252 | 4,797,079 | **4,856,872** | 302,663 | **6.08%** ⚠️ |
| nlohmann | 解析 | 10,322,415 | 10,548,331 | 10,390,717 | 10,375,594 | 10,918,962 | **10,390,717** | 242,999 | **2.31%** |
| nlohmann | 序列化 | 2,306,270 | 2,405,509 | 2,315,729 | 2,331,431 | 2,310,615 | **2,315,729** | 41,139 | **1.76%** |
| RapidJSON | 解析 | 2,549,733 | 2,564,542 | 2,594,910 | 2,450,492 | 2,491,759 | **2,549,733** | 58,265 | **2.30%** |
| RapidJSON | 序列化 | 1,510,138 | 1,519,875 | 1,513,469 | 1,529,546 | 1,526,057 | **1,519,875** | 8,179 | **0.54%** |
| simdjson | 解析 | 654,385 | 671,630 | 678,289 | 669,032 | 658,277 | **669,032** | 9,823 | **1.47%** |

单位 ns/op。**单样本窗口**：C++ 每轮 0.9–1.2 s；Go 1 s。
**CV**：8 个指标 < 5%；**Go 序列化 6.08%** 是唯一例外（§9.2）。

**倍率（对标 ÷ 本项目）**：

| 指标 | 本项目 | Go | nlohmann | RapidJSON | simdjson |
|---|---:|---:|---:|---:|---:|
| 解析 | 7.462 ms | 20.046 ms（**2.69× ✅**） | 10.391 ms（**1.39× ✅**） | 2.550 ms（**0.34× ❌**） | 0.669 ms（**0.09× ❌**） |
| 序列化 | 4.423 ms | 4.857 ms（**1.10× ✅**） | 2.316 ms（**0.52× ❌**） | 1.520 ms（**0.34× ❌**） | — |

> **规模效应（重要）**：序列化对 nlohmann 从 78 B 的 `0.78×`（⚠️）掉到 1 MB 的
> `0.52×`（❌）；解析对 nlohmann 从 1.16× 升到 1.39×（利好）——说明本项目 `dump`
> 有**随输入增大的额外开销**，`parse` 没有。已登记 `VS-INDUSTRY.md` §2 第 5 项。

### 5.1 只读快路径 `ParseJsonView`（**工作区未提交 API，实验数据**）

> 采集期间 `tools/json.hpp` 出现 **+117 行未提交改动**（另一个 agent 在加
> `ParseJsonView`：只解析成 `Document`（arena + 扁平池），**不转 `Json` 树**）。
> **HEAD 仍是 `55ed7e3`，该 API 尚未提交**；这组数字只用于回答
> 「删掉树转换能省多少」，**不进 `VS-INDUSTRY.md` 主表**。

**命令**：`REF_TARGET_MS=300|900 bash /tmp/ref2/run_view.sh <input> <tag>`（两实现同轮交替，5 轮）

| 数据集 | `ParseJson`（转树） | `ParseJsonView`（不转树） | 加速 |
|---|---:|---:|---:|
| **78 B**（300 ms × 5 轮） | **646.19 ns**（CV 1.57%） | **254.26 ns**（CV 2.45%） | **2.54×** |
| 1 MB（900 ms × 5 轮） | 同批对照失效（见下） | 1,565,448 ns（CV 2.37%） | — |

**5 轮原始值（78 B）**：

| 实现 | 轮1 | 轮2 | 轮3 | 轮4 | 轮5 | 中位 | CV |
|---|---:|---:|---:|---:|---:|---:|---:|
| `ParseJson` | 657.33 | 631.03 | 646.19 | 641.68 | 656.59 | **646.19** | 1.57% |
| `ParseJsonView` | 261.08 | 254.26 | 258.73 | 252.82 | 244.92 | **254.26** | 2.45% |

**1 MB 同批对照为什么失效**：`bench_go2cpp` 的 5 轮里出现
`ops=228 total_ms=2265.9 ns_per_op=9,938,291`——**单样本 2.27 s，超出 1 s 窗口**，
且该批 CV 16.1%；同窗口 `load1` 0.85–0.98、15 分钟均值升到 1.06，是**外部负载**打断。
按协议**不采用**该批 `ParseJson` 值、也不做 1 MB 倍率判定；
§5 的正式 `ParseJson` 值（7.462 ms，CV 1.47%）来自更干净的窗口。

**含义**：78 B 上「解析 + 转树」总耗时 646 ns，其中**转树占 392 ns（60%）**。
与 §7 根因一致（每节点 `map`/`vector` 分配）。若 `tools/json.hpp` 按计划演进为
只读路径优先，解析时间可接近减半——但**这不是当前 API 的正式性能**，
台账仍按 `ParseJson` 记录。

---

## 6. 判定（按 `VS-INDUSTRY.md` §0.1，倍率 = 对标 ÷ 本项目）

| 项 | 78 B 倍率 | 1 MB 倍率 | 判定 |
|---|---:|---:|---|
| 解析 vs Go | **2.55× 快** | **2.69× 快** | `✅ 达标` |
| 解析 vs nlohmann | **1.16× 快** | **1.39× 快** | `✅ 达标` |
| 解析 vs RapidJSON | **0.27×** | **0.34×** | **`❌ 待优化`** |
| 解析 vs simdjson | **0.11×** | **0.09×** | **`❌ 待优化`** |
| 序列化 vs Go | **3.73× 快** | **1.10× 快** | `✅ 达标` |
| 序列化 vs nlohmann | **0.78×** | **0.52×** | `⚠️` → **`❌ 待优化`**（规模效应） |
| 序列化 vs RapidJSON | **0.47×** | **0.34×** | **`❌ 待优化`** |

---

## 7. 差距的根因（**架构级，不是 bug**）

| # | 原因 | 证据 |
|---|---|---|
| **1** | **本项目 `Json` 是 DOM 树**：`std::vector<Json>` + `std::map<std::string, Json>` | `tools/json.hpp`（`array_t` / `object_t`）；**每个节点一次堆分配**，`map` 是红黑树 |
| **2** | **RapidJSON 用紧凑 `Value`**（16 字节 union）+ **SSE4.2 跳过空白** | RapidJSON 官方文档；本机 parse 2.55 ms / 1 MB（394 MB/s） |
| **3** | **simdjson 用 SIMD 全量**（两阶段 + 惰性 DOM） | simdjson 官方；本机 1 MB parse 0.669 ms（1.50 GB/s） |
| **4** | **本项目 `dump` 走 `std::string` 拼接**，无 SIMD、无预分配估算 | `dump()` 实现；1 MB 4.42 ms（227 MB/s），规模越大越吃亏 |

**关键判断**：**慢是「用树结构换语义便利」的代价**——`Json` 支持任意修改/遍历/`operator[]`，
RapidJSON 的 `Value` 也支持但更紧凑，simdjson **只读**（要二次解析才能改）。
**不能简单说「我们实现差」**——但**「1 MB 解析 135 MB/s」确实达不到工业级**，
**必须标记待优化**。

---

## 8. 优化方向（**待后续处理，本次只标记**）

| # | 方向 | 预期收益 | 代价 |
|---|---|---|---|
| **1** | **`array_t` 换自定义紧凑容器**（同 `#44` 的 `B-min`） | parse/dump 各 -20% 内存 + 分配次数 | ~30 处改动 |
| **2** | **`object_t` 从 `std::map` 换 `flat_map`/`vector<pair>`** | **map 的每节点红黑树开销是大头** | 中 |
| **3** | **解析器加 SIMD 跳空白/字符串扫描**（照 RapidJSON 的 SSE4.2） | parse **可能 -40%** | 大（要写 SIMD） |
| **4** | **`dump` 预分配 + 手写 itoa/dtoa** | dump -30% | 中 |
| **5** | **arena 分配器**（`os` 已有 `arena`，31.96 ns） | 消除每节点 `new` | 中 |

**注意**：**simdjson 的 9–11× 追不上**（它是 SIMD 专用 + 只读）；
**目标定为「追上 RapidJSON 的 0.9×」更现实**。

---

## 9. CV 未达标与门禁记录（如实）

### 9.1 低负载门禁序列

| 批次 | 用途 | 检查次数 | `load1` 范围 | 中位 | 拒绝次数 | 等待 |
|---|---|---:|---:|---:|---:|---:|
| `small_t150` | 首采（150 ms）→ 作废（dump CV 5.60%） | 25 | 0.71–0.77 | 0.73 | 0 | 0 s |
| `small` | **正式**（300 ms） | 25 | 0.47–0.70 | 0.58 | 0 | 0 s |
| `input1mb` | 首采（300 ms）→ 作废（CV 6–18%） | 31 | 0.65–**1.58** | 0.91 | **6** | **360 s** |
| `input1mb_t900` | **正式**（900 ms） | 26 | 0.60–**1.01** | 0.75 | **1** | **60 s** |
| `go1mb_1s` | Go 单独重跑（1 s） | 5 | 0.61–0.69 | 0.64 | 0 | 0 s |

**被门禁挡下的原文（未开跑，等 60 s 后重检）**：

```text
14:07:58 load1=1.02 loadavg=1.02 1.08 1.55 1/434 292240 gate=0
14:09:15 load1=1.58 loadavg=1.58 1.16 1.54 1/430 313851 gate=0
14:10:25 load1=1.07 loadavg=1.07 1.07 1.48 2/509 322825 gate=0
14:11:30 load1=1.42 loadavg=1.42 1.17 1.49 3/507 322890 gate=0
14:12:37 load1=1.48 loadavg=1.48 1.23 1.49 3/507 322953 gate=0
14:13:40 load1=1.50 loadavg=1.50 1.28 1.49 2/414 323176 gate=0
14:16:43 load1=1.01 loadavg=1.01 1.07 1.36 2/408 354413 gate=0
```

> 14:09–14:14 那段是同一台 WSL 上**其它进程**的负载，不是本次基准进程；
> 正式两批数据开跑时 `load1` 均 < 1.0。

### 9.2 CV 超标与改基准

| 阶段 | 超标项 | CV | 处理 |
|---|---|---|---|
| 小对象首采（150 ms） | go2cpp 序列化 | **5.60%** | 样本提到 **300 ms**，5 轮重采 → **1.43%** |
| 1 MB 首采（300 ms） | nlohmann 解析 / 序列化 | **16.12% / 17.65%** | 样本提到 **900 ms**，5 轮重采 → **2.31% / 1.76%** |
| 1 MB 首采（300 ms） | RapidJSON 解析 / 序列化 | **6.12% / 6.37%** | 同上 → **2.30% / 0.54%** |
| 1 MB 首采（300 ms） | Go 序列化 | **6.18%** | 见下 |
| 1 MB 正式（900 ms） | Go 序列化 | **6.08%** | **未压到 5% 以下** |

**Go 序列化 6.08%（唯一未达标）**：
- 已尝试 `-benchtime` **500 ms → 900 ms → 1 s**（`b.N` 约 26 → 219 → 230），
  CV = **6.18% → 5.42% → 6.08%**，**不随样本长度下降**；
- 逐轮值 `4.857 / 4.776 / 5.505 / 4.959 / 4.797 ms`，第 3 轮 `+10%` 是离群；
  `BenchmarkMarshal` 每 op 分配 ~1 MB，GC 周期与轮次相位不齐——**被测运行时自身抖动**；
- **没有**靠重跑挑一组；5 轮原值保留，CV 如实标注；
- 主判定用**小对象**（Go 序列化 CV 1.42%），1 MB 的 Go 行只作规模参考。

---

## 10. 与首版「单次粗测」的差异（`5841b07`，已被本版替换）

| 实现/指标 | 首版单次 | 本版 5 轮中位 | 差异 |
|---|---:|---:|---:|
| go2cpp 解析 | 7,342,091 | 7,462,042 | **+1.6%** |
| go2cpp 序列化 | 3,719,393 | 4,422,839 | **+18.9%** |
| nlohmann 解析 | 12,351,924 | 10,390,717 | **−15.9%** |
| nlohmann 序列化 | 2,528,726 | 2,315,729 | **−8.4%** |
| RapidJSON 解析 | 2,588,530 | 2,549,733 | **−1.5%** |
| RapidJSON 序列化 | 1,493,048 | 1,519,875 | **+1.8%** |
| simdjson 解析 | 652,403 | 669,032 | **+2.5%** |

**为什么差**：首版是**单次** `RunAdaptive`（150 ms 样本、`n≈20–40`，无 CV），
本版是 900 ms × 5 轮（`n≈120–220`）。18.9% 的 dump 差异超出批内 CV（2.16%），
最可能是首版单次样本撞上了 CPU 频率/分配器抖动——**单次值本身无法复现，本版才有 std**。
**判定不受影响**：两版都 <0.7× vs RapidJSON；对 nlohmann 序列化首版 0.68×（贴线）、
本版 0.52×（明确不合格），都记为 `❌ 待优化`。

---

## 11. 复现命令

```bash
# 输入
/tmp/ref/bin/dump_small > /tmp/ref/small.json      # 78 B
python3 /tmp/ref/gen_input.py                      # 1 MB

# 编译（四个 C++ 同一套 -O2 -DNDEBUG）
ROOT=/UserData/CodexWorkSpace/Go2cpp; B=$ROOT/.build-perf
g++ -O2 -std=c++20 -DNDEBUG -I$ROOT/include -I$ROOT/third_party -I$ROOT -I/tmp/ref \
    /tmp/ref/bench_go2cpp.cpp -o /tmp/ref/bin/bench_go2cpp \
    -L$B -Wl,-rpath,$B -lpthread -lgo2cpp_json -lgo2cpp_error
g++ -O2 -std=c++20 -DNDEBUG -I/tmp/ref /tmp/ref/bench_nlohmann.cpp -o /tmp/ref/bin/bench_nlohmann
g++ -O2 -std=c++20 -DNDEBUG -I/tmp/ref /tmp/ref/bench_rapidjson.cpp -o /tmp/ref/bin/bench_rapidjson
g++ -O2 -std=c++20 -DNDEBUG -I/tmp/ref -I/tmp/ref/simdjson-inst/usr/include \
    /tmp/ref/bench_simdjson.cpp -o /tmp/ref/bin/bench_simdjson \
    /tmp/ref/simdjson-inst/usr/lib/x86_64-linux-gnu/libsimdjson_static.a -lpthread

# 采集（每轮前门禁 + 绑核 10）
REF_TARGET_MS=300 bash /tmp/ref/run_bench.sh /tmp/ref/small.json small
REF_TARGET_MS=900 BENCHTIME=900ms bash /tmp/ref/run_bench.sh /tmp/ref/input.json input1mb_t900
bash /tmp/ref/go_only.sh /tmp/ref/input.json /tmp/ref/results/go1mb_1s 1s

# 统计（5 轮中位 / std / CV / 倍率）
python3 /tmp/ref/final_table.py
```

**输出片段（正式批次轮 1，原文）**：

```text
# go2cpp（small）
go2cpp bytes=78 root_size=5
json_parse ops=502973 total_ms=328.144 ns_per_op=652.408
json_dump ops=1038173 total_ms=325.301 ns_per_op=313.340

# nlohmann（small）
nlohmann bytes=78 root_size=5 version=3.11.3
json_parse ops=414572 total_ms=336.441 ns_per_op=811.539
json_dump ops=1372194 total_ms=327.020 ns_per_op=238.319

# rapidjson（small）
rapidjson bytes=78 root_size=5
json_parse ops=1847901 total_ms=330.056 ns_per_op=178.611
json_dump ops=2321884 total_ms=341.053 ns_per_op=146.886

# simdjson（small；只有解析）
simdjson bytes=78 nodes=9 version=3.6.4
json_parse ops=4303789 total_ms=326.601 ns_per_op=75.887

# Go（small）
BenchmarkParse   	  536184	      1662 ns/op	  46.94 MB/s	     720 B/op	      25 allocs/op
BenchmarkMarshal 	  897904	      1189 ns/op	  65.58 MB/s	     288 B/op	      15 allocs/op
```

**复现文件（都在 `/tmp/ref`，不入仓库）**：`ref_bench.hpp`、四个 `bench_*.cpp`、
`gojson/`、`dump_small.cpp`、`gen_input.py`、`run_bench.sh`、`go_only.sh`、
`analyze.py`、`final_table.py`、`results/{small,small_t150,input1mb,input1mb_t900,go1mb_1s}/`、
`simdjson-inst/`。

> **原始日志状态（如实）**：采集完成后、写文档期间，**`/tmp/ref` 被外部进程整体删除**
> （不是本 agent 的操作；同机有并行 agent）。原始 5 轮日志、`simdjson-inst/` 已不可访问。
> 本文件的 5 轮值取自删除前的 `final_table.py` 汇总输出（会话内留档，逐轮值已抄进 §4/§5）。
> `/tmp/ref2` 是事后**重建的最小环境**（只含 `go2cpp` / `ParseJsonView` 基准 + 两套输入），
> 用于 §5.1 的对照；四个工业库与 Go 的采集环境按 §11 命令可完整重建。

---

## 12. 局限

1. **WSL2 虚拟化**：不是裸金属；宿主负载会抬高尾延迟，数据只用于同机相对倍率。
2. **simdjson 只比解析**：DOM-on-demand，没有与 `dump` 对等的通用序列化；表里留空而不是凑数。
3. **Go 与 C++ 编译模型不同**：gc 编译器 + GC，无法与 `-O2 -DNDEBUG` 逐项对齐。
4. **1 MB 的 Go 序列化 CV 6.08%**：运行时抖动，未达 `CV < 5%`；主判定用小对象。
5. **序列化输入是「解析后的 DOM」**：四实现同流程；与 `linux.md` 的「构造 small 再 dump」
   结构等价但非同一对象来源，差异已在 §4.1 的 ±3% 对照体现。
6. **`ParseJsonView` 是实验数据**：采集时 `tools/json.hpp` 有**未提交**的 +117 行
   （新增 `ParseJsonView`），HEAD 仍是 `55ed7e3`；78 B 对照（2.54×）可信，
   1 MB 同批对照因外部负载失效（§5.1）。该 API 提交后应重测并重新判定，
   **本表不把它算进台账倍率**。
7. **数字不能跨机器/跨编译器引用**：换 CPU、内核、g++/Go 版本后必须重测。
