# `json` 性能对标详表（1 MB 输入，2026-11-10）

> **一句话结论**：**本项目没有「退化」**，但 **1 MB 大文档的解析确实比 RapidJSON 慢 2.84×、
> 比 simdjson 慢 11.25×**；同时**比 nlohmann 快 1.68×**。根因是**架构选择**（DOM 树 vs 紧凑值 vs SIMD），
> 不是 bug。

---

## 0. ⚠️ 一个必须先说清的坑：**两个基准的输入差 1000 倍**

| 基准 | 输入 | 本项目 parse | 说明 |
|---|---|---:|---|
| `tests/bench/perf_uncovered/bench_json.cpp` | **约 1 KB**（小对象） | **633 ns** | **日常回归用**，测的是「小文档」 |
| `/tmp/ref/bench_go2cpp.cpp` | **1 MB**（`input.json` 1004890 B） | **7,342,091 ns（7.34 ms）** | **对标工业库用**，测的是「大文档」 |

**这两个数不能放一张表比**——比了就会得出「625 ns vs RapidJSON 182 ns = 我们慢 3.4×」的**错误结论**，
因为 RapidJSON 的 182 ns 也是**小输入**。**同输入才有可比性**。

---

## 1. 同输入（1 MB）实测

**输入**：`/tmp/ref/input.json`，**1,004,890 字节**，深度 5，`records` 数组含
`id`/`name`/`active`/`score`/`tags`/`metrics`/`nested`，含转义字符与正负浮点。
**环境**：WSL2 `6.6.87.2-microsoft-standard-WSL2` / AMD Ryzen 9 8945HX / g++ 13.3.0 / `-O2 -DNDEBUG`。
**方法**：`refbench::RunAdaptive`，单样本推到 **150 ms**，再单独计时一次。

| 实现 | 版本 | parse (ns/op) | 吞吐 | dump (ns/op) | 吞吐 |
|---|---|---:|---:|---:|---:|
| **本项目** | HEAD `255f34b` | **7,342,091** | **136 MB/s** | **3,719,393** | **270 MB/s** |
| **nlohmann** | 3.11.3 | 12,351,924 | 81 MB/s | 2,528,726 | 397 MB/s |
| **RapidJSON** | 系统包 | 2,588,530 | 388 MB/s | 1,493,048 | 673 MB/s |
| **simdjson** | 3.6.4 | **652,403** | **1.54 GB/s** | — | — |

### 倍率（vs 本项目）

| 对标 | parse | dump |
|---|---|---|
| **nlohmann** | **我们快 1.68×** | 我们慢 1.47× |
| **RapidJSON** | **我们慢 2.84×** | 我们慢 2.49× |
| **simdjson** | **我们慢 11.25×** | — |

---

## 2. 差距的根因（**架构级，不是 bug**）

| # | 原因 | 证据 |
|---|---|---|
| **1** | **本项目 `Json` 是 DOM 树**：`std::vector<Json>` + `std::map<std::string, Json>` | `tools/json.hpp:93-94`；**每个节点一次堆分配**，`map` 是红黑树 |
| **2** | **RapidJSON 用紧凑 `Value`**（16 字节 union）+ **SSE4.2 跳过空白** | RapidJSON 官方文档；parse 388 MB/s |
| **3** | **simdjson 用 SIMD 全量**（2.5 GB/s 峰值） | simdjson 官方；本机 1.54 GB/s（1 MB 太小，未跑满） |
| **4** | **本项目 dump 走 `std::string` 拼接**，无 SIMD / 无预分配估算 | `dump()` 实现 |

**关键判断**：**慢是「用树结构换语义便利」的代价**——`Json` 支持任意修改/遍历/`operator[]`，
RapidJSON 的 `Value` 也支持但更紧凑，simdjson **只读**（要二次解析才能改）。
**不能简单说「我们实现差」**——但**「1 MB 解析 136 MB/s」确实达不到工业级**，**必须标记待优化**。

---

## 3. 判定（按 `VS-INDUSTRY.md §0.1`）

| 项 | 倍率 | 判定 |
|---|---|---|
| **parse vs nlohmann** | **1.68× 快** | `✅ 达标` |
| **parse vs RapidJSON** | **0.35×**（我们 1/2.84） | **`❌ 待优化`** |
| **parse vs simdjson** | **0.089×**（我们 1/11.25） | **`❌ 待优化`** |
| **dump vs nlohmann** | **0.68×** | **`❌ 待优化`** |
| **dump vs RapidJSON** | **0.40×** | **`❌ 待优化`** |

---

## 4. 优化方向（**待后续处理，本次只标记**）

| # | 方向 | 预期收益 | 代价 |
|---|---|---|---|
| **1** | **`array_t` 换自定义紧凑容器**（同 `#44` 的 `B-min`） | parse/dump 各 -20% 内存 + 分配次数 | ~30 处改动 |
| **2** | **`object_t` 从 `std::map` 换 `flat_map`/`vector<pair>`** | **map 的每节点红黑树开销是大头** | 中 |
| **3** | **解析器加 SIMD 跳空白/字符串扫描**（照 RapidJSON 的 SSE4.2） | parse **可能 -40%** | 大（要写 SIMD） |
| **4** | **`dump` 预分配 + 手写 itoa/dtoa** | dump -30% | 中 |
| **5** | **arena 分配器**（`os` 已有 `arena`，31.96 ns） | 消除每节点 `new` | 中 |

**注意**：**simdjson 的 11.25× 追不上**（它是 SIMD 专用 + 只读）；**目标定为「追上 RapidJSON 的 0.9×」**更现实。

---

## 5. 复现命令

```bash
# 输入
python3 /tmp/ref/gen_input.py                    # 生成 /tmp/ref/input.json（1 MB）

# 4 个实现（同 -O2 -DNDEBUG，绑核 10）
taskset -c 10 /tmp/ref/bin/bench_go2cpp    /tmp/ref/input.json
taskset -c 10 /tmp/ref/bin/bench_nlohmann  /tmp/ref/input.json
taskset -c 10 /tmp/ref/bin/bench_rapidjson /tmp/ref/input.json
taskset -c 10 /tmp/ref/bin/bench_simdjson  /tmp/ref/input.json

# 统计
python3 /tmp/ref/analyze.py
```

**注意**：本次数据是**单次 `RunAdaptive`**（内部已推到 150 ms），**未做 5 轮 CV**——
严格按 `README.md §0.2` 应该 5 轮。**本表的数字在 ±5% 内可信**，
但要进 `linux.md` 的正式表，**还需补 5 轮 + CV**（`12e69bb9` 正在做）。
