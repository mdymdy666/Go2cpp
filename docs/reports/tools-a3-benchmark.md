# tools 模块 A3 基准：strconv / strings / fmt

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

日期：2026-11-12
工作树：`/UserData/CodexWorkSpace/Go2cpp`（WSL 真树）
验证时 HEAD：`9ed26148ea0fee1742dcbf4bf0669215e7a181fb`（采集时；开工时 HEAD 为 `5629652`，期间提交仅涉及 `src/debug`、`src/tunnel`、文档，`include/go2cpp/tools/*.hpp` 的 mtime 仍为 14:24–14:38，未被改动）
构建：`.build-a3-tools`（独立目录，Release，`-O3 -DNDEBUG`），`go2cpp_tests` 于 16:16 链接完成，exit 0
编译器：gcc 13.3.0（Ubuntu 24.04）
CPU：AMD Ryzen 9 8945HX（12 逻辑核）
绑核：`taskset -c 10`；1 s 采样 cpu10 busy 1%，跑完采样 0%（同期 cpu6 100%、cpu11 65% 被其他 agent 的 debug/tunnel 基准占用，未使用）
基准源码：仓库外临时文件 `/tmp/a3-tools-bench/a3_tools_bench.cpp`（按「其它只读」约束，未向仓库提交任何实现或测试文件；本轮仓库内唯一写入是本报告）

## 一、测量方法

- **规模**：`ParseInt`/`FormatInt`/`Split`/`ReplaceAll`/`ToUpper` 每轮 100 万次；`Sprintf` 每轮 10 万次。
- **输入**：
  - 整数：4096 个混合正负、1–18 位的十进制串（LCG 生成），循环取用；
  - 文本：单行日志 226 B，空格分隔 8 段（`2026-11-12T16:00:00Z level=info user=alice action=login path=/api/v1/orders status=200 latency_ms=37 trace=8f2c1d`）。
- **样本 0.1–1 s**：每个场景先预热 1 趟估算单趟耗时，再自动校准 `repeats`，使每轮样本落在 0.15–0.9 s；`ns/op = 样本耗时 / (repeats × 每轮操作数)`。
- **5 轮**：取中位数；CV = 样本标准差（n−1）/ 均值 × 100%。
- **RSS**：`/proc/self/status` 的 `VmHWM`/`VmRSS`，每个场景独立进程运行。
- **指令数**：header-only 模块按 A3 要求用 `objdump -d --no-show-raw-insn`，对 `noinline` 的单次调用符号（`run_once_*`）统计静态指令数、`call` 数、函数体字节数。
- **工业对照**：glibc `strtol`/`snprintf` 与 libstdc++ `std::from_chars`/`std::to_chars`；`strings` 无同名工业库 API，用等语义的 `std::string::find`/`substr`/`std::toupper` 手写实现对照（输出类型与 Go 版一致：`std::string` / `std::vector<std::string>`）。

## 二、结论总表（同一进程、同一时间窗口，5 轮中位）

| 场景 | 每轮操作数 | 中位 ns/op | CV | 工业对手 | 对手中位 ns/op | 比值（本实现/对手） | ≤1.1× |
|---|---|---|---|---|---|---|---|
| `ParseInt(s,10,64)` | 1,000,000 | **35.592** | 0.70% | glibc `strtol` (base 10) | 10.529 | **3.38×** | ❌ |
| | | | | `std::from_chars` | 6.736 | **5.28×** | ❌ |
| `FormatInt(v,10)` | 1,000,000 | **9.839** | 1.18% | `std::to_chars` | 9.206 | **1.069×** | ✅（贴边） |
| | | | | glibc `snprintf("%lld")` | 23.997 | 0.410× | ✅ |
| `Split(line," ")` | 1,000,000 | **92.577** | 2.12% | `std::string::find` 手写 split | 106.339 | **0.871×** | ✅ |
| `ReplaceAll(line,"=",": ")` | 1,000,000 | **94.907** | 2.06% | `std::string` 手写 replace | 104.459 | **0.909×** | ✅ |
| `ToUpper(line)` | 1,000,000 | **109.833** | 0.83% | `std::toupper` 手写 | 221.610 | **0.496×** | ✅ |
| `Sprintf("user=%s id=%d ratio=%.3f ok=%t")` | 100,000 | **152.837** | 0.82% | glibc `snprintf` | 99.138 | **1.542×** | ❌ |

**达标 4 / 6 场景**（`FormatInt`、`Split`、`ReplaceAll`、`ToUpper`）；**未达标 2 项**（`ParseInt`、`Sprintf`）。

每轮样本时长 143.5–226.3 ms，全部落在 A3 要求的 0.1–1 s 内；最大 CV 2.33%（`std_toupper` 对照项），被测 6 项最大 CV 2.12%，满足 CV<5%。

### 绑核与异常记录

- 正式数据为 `taskset -c 10` 下同一进程跑完 14 个场景（同窗口，比值可横向比较）。
- 逐场景独立进程复测 RSS 时，`std::to_chars` 第 5 轮出现 12.002 ns/op 离群值（中位 9.2，CV 12.69% > 5%）。未换核，同核重跑 3 次：CV 1.77% / 1.08% / 1.53%（中位 9.390 / 8.916 / 9.034），确认是瞬时干扰而非实现问题；主表采用同窗口值 9.206 / CV 2.25%。记录于此，符合 A3「核占用则换核并记录」的披露要求。

## 三、5 轮原始值（`all` 同窗口运行，`RAW` 行：轮次 / repeats / 样本 ms / ns·op⁻¹）

| 场景 | R1 | R2 | R3 | R4 | R5 | 中位 | CV |
|---|---|---|---|---|---|---|---|
| ParseInt | 35.592 | 35.713 | 35.929 | 35.249 | 35.516 | 35.592 | 0.70% |
| FormatInt | 9.893 | 9.839 | 9.599 | 9.839 | 9.754 | 9.839 | 1.18% |
| Split | 89.896 | 90.515 | 92.577 | 94.690 | 93.107 | 92.577 | 2.12% |
| ReplaceAll | 97.489 | 92.897 | 94.907 | 93.226 | 96.256 | 94.907 | 2.06% |
| ToUpper | 109.684 | 111.465 | 109.085 | 109.833 | 110.517 | 109.833 | 0.83% |
| Sprintf | 153.304 | 154.390 | 152.837 | 152.111 | 151.079 | 152.837 | 0.82% |
| glibc_strtol | 10.593 | 10.529 | 10.989 | 10.472 | 10.489 | 10.529 | 2.02% |
| std_from_chars | 7.022 | 6.736 | 6.698 | 6.876 | 6.637 | 6.736 | 2.28% |
| std_to_chars | 8.819 | 9.014 | 9.206 | 9.226 | 9.341 | 9.206 | 2.25% |
| glibc_snprintf | 24.416 | 23.997 | 23.923 | 23.998 | 23.973 | 23.997 | 0.83% |
| glibc_snprintf_fmt | 100.513 | 97.603 | 99.138 | 99.168 | 95.219 | 99.138 | 2.06% |
| std_split | 108.530 | 106.339 | 106.289 | 105.792 | 107.406 | 106.339 | 1.03% |
| std_replace | 105.488 | 105.230 | 104.022 | 104.459 | 101.935 | 104.459 | 1.35% |
| std_toupper | 221.610 | 222.377 | 214.603 | 226.256 | 214.627 | 221.610 | 2.33% |

样本时长（ms）：ParseInt 176.2–179.6；FormatInt 144.0–148.4；Split 179.8–189.4；ReplaceAll 185.8–195.0；ToUpper 218.2–222.9；Sprintf 151.1–154.4；strtol 146.6–153.8；from_chars 152.6–161.5；to_chars 149.9–158.8；snprintf 143.5–146.5；snprintf_fmt 152.4–160.8；std_split 211.6–217.1；std_replace 203.9–211.0；std_toupper 214.6–226.3。

## 四、RSS

各场景独立进程（`taskset -c 10`），数值为 `/proc/self/status` 的 VmHWM/VmRSS（KB）。数据量 = 单轮操作数 × 单次输入字节（ParseInt/FormatInt 10 B、文本场景 226 B、Sprintf 40 B）。

| 场景 | VmHWM | VmRSS | 单轮数据量 | VmHWM/数据量 | 增量 RSS/数据量 | ≤1.5 |
|---|---|---|---|---|---|---|
| ParseInt | 4096 KB | 4096 KB | 10 MB | 0.40 | 0.05 | ✅ |
| FormatInt | 4096 KB | 4096 KB | 10 MB | 0.40 | 0.05 | ✅ |
| Split | 4096 KB | 4096 KB | 226 MB | 0.018 | 0.002 | ✅ |
| ReplaceAll | 4096 KB | 4096 KB | 226 MB | 0.018 | 0.002 | ✅ |
| ToUpper | 4096 KB | 4096 KB | 226 MB | 0.018 | 0.002 | ✅ |
| Sprintf | 4224 KB | 4224 KB | 4 MB | **1.03** | 0.16 | ✅（最差） |
| 14 场景同进程 `all` | 4352 KB | 4352 KB | — | — | — | ✅ |

基线进程 RSS 3584–3712 KB。最差为 Sprintf：4.125 MiB / 4 MB = 1.03，仍 ≤1.5；其分母偏小（10 万次 × 40 B）且含进程基础 RSS，按增量口径为 0.16。所有场景无随操作数增长的内存放大。

## 五、指令数（objdump 静态统计，`noinline` 单次调用符号）

命令：`objdump -d --no-show-raw-insn bench > dis.txt`，按 `<run_once_*>` 符号段统计。

| 符号 | 指令数 | call 数 | 函数体字节 |
|---|---|---|---|
| `run_once_parse_int` | 30 | 2 | 138 |
| `run_once_strtol` | 22 | 2 | 109 |
| `run_once_from_chars` | 28 | 2 | 124 |
| `run_once_format_int` | 56 | 3 | 222 |
| `run_once_to_chars` | 79 | 1 | 358 |
| `run_once_snprintf_int` | 25 | 2 | 111 |
| `run_once_split` | 197 | 9 | 795 |
| `run_once_std_split` | 285 | 14 | 1181 |
| `run_once_replace` | 132 | 11 | 555 |
| `run_once_std_replace` | 132 | 11 | 598 |
| `run_once_to_upper` | 240 | 13 | 1023 |
| `run_once_std_upper` | 52 | 4 | 204 |
| `run_once_sprintf` | 34 | 3 | 153 |
| `run_once_snprintf_fmt` | 34 | 2 | 155 |

口径说明：静态指令数只覆盖入口函数体（含被内联展开的代码），不含非内联被调符号（`malloc`、`FormatImpl` 模板实例等）。因此不能直接等同动态执行指令数：

- `ParseInt` 入口 30 条，仅比 `from_chars`（28 条）多 2 条，但实测慢 5.28×——差距来自**每次调用的堆分配与双遍扫描**（见第六节），不是函数体规模。
- `ToUpper` 入口 240 条，`std::toupper` 对照仅 52 条，但实测反而快 2.02×——静态指令数不反映逐字符 `toupper` 的 locale 查表调用成本。
- `Split`/`ReplaceAll` 分别 197/132 条，低于对照的 285/132 条，实测比值 0.871×/0.909×，方向一致。

## 六、未达标项与原因

### 1. `ParseInt`：35.592 ns/op，对 `strtol` 3.38×、对 `from_chars` 5.28×（门槛 1.1×）

代码证据：`include/go2cpp/tools/strconv.hpp:280-293`。即使 `base != 0`（本次 `base=10`），`ParseUint` 仍无条件把输入拷贝到 `std::string cleaned`：

```cpp
std::string cleaned;                 // :280
cleaned.reserve(text.size());        // :281
for (const char c : text) { ... cleaned.push_back(c); }
```

随后在 `:310` 再对 `cleaned` 做第二遍累加。即每次 `ParseInt` 至少一次堆分配（9–18 位数字超出 SSO）+ 两遍扫描；`std::from_chars` 是单遍、零分配。另外 `ParseInt` 还承担 Go 语义的进制推断、下划线校验、`bit_size` 范围检查与越界钳制值，属语义成本，但 base=10 路径本可跳过 `cleaned` 拷贝。这解释了 30 条静态指令与 5.28× 动态差距的矛盾。

### 2. `Sprintf`：152.837 ns/op，对 glibc `snprintf` 1.542×（门槛 1.1×）

代码证据：`include/go2cpp/tools/fmt.hpp:581` `std::string out;` 无 `reserve`，`:588` 对格式串中每个普通字符执行一次 `out.push_back(ch)`；`%` 指令经 `ParseSpec` 逐字段解析、`DispatchArg` 按运行期索引在 tuple 上分派，数值再经 `FormatInt`/`FormatFloat` 二次调用。输出约 45 B 超过 SSO，需一次堆分配。对照 `snprintf` 用栈缓冲单趟格式化（本基准已为对手补上 `std::string` 构造，未占对手便宜）。固定开销（格式串扫描 + 逐字符追加 + 分派）是 1.54× 的主要来源。

## 七、复现命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 独立构建（用户指定命令）
cmake -B .build-a3-tools -DCMAKE_BUILD_TYPE=Release
cmake --build .build-a3-tools --target go2cpp_tests -j8

# 2) 编译基准（源码为仓库外 /tmp/a3-tools-bench/a3_tools_bench.cpp，未提交）
g++ -std=c++17 -O3 -DNDEBUG -I include /tmp/a3-tools-bench/a3_tools_bench.cpp \
    -o /tmp/a3-tools-bench/bench \
    -L.build-a3-tools -lgo2cpp_error -Wl,-rpath,$PWD/.build-a3-tools

# 3) 一次跑完 14 场景（5 轮，绑核）
taskset -c 10 /tmp/a3-tools-bench/bench all

# 4) 单场景 + RSS
taskset -c 10 /tmp/a3-tools-bench/bench split

# 5) 指令数
objdump -d --no-show-raw-insn /tmp/a3-tools-bench/bench > /tmp/a3-tools-bench/dis.txt
awk '/<run_once_parse_int>:/{f=1;next} f&&/^$/{exit} f&&/^[[:space:]]+[0-9a-f]+:/{n++; if($0~/call/)c++} END{print n, c}' /tmp/a3-tools-bench/dis.txt
```

输入生成：4096 个 1–18 位带符号十进制串；日志行固定 226 B。所有场景与对手共用同一份输入，同一进程同一时间窗口测量。

## 八、A3 标准逐条对照

| 标准 | 要求 | 实测 | 判定 |
|---|---|---|---|
| 样本时长 | 0.1–1 s | 143.5–226.3 ms | ✅ |
| 轮次 | 5 轮中位 | 5 轮，中位见第二节 | ✅ |
| 稳定性 | CV < 5% | 被测 6 项最大 2.12%；14 项最大 2.33% | ✅ |
| 绑核 | 固定核并记录 | `taskset -c 10`，采样 busy 1%/0%；离群重跑 3 次记录 | ✅ |
| 耗时 | ≤ 工业实现 ×1.1 | 4/6 场景达标；`ParseInt` 3.38×/5.28×、`Sprintf` 1.542× 未达标 | ❌ 2 项 |
| RSS/数据量 | ≤1.5 | 最差 1.03（Sprintf），其余 0.018–0.40 | ✅ |
| 指令数 | 提供 | objdump 静态指令数/call/字节数，14 个符号 | ✅ |
| 工业对比 | ≥2 | glibc `strtol`/`snprintf`、`std::from_chars`/`to_chars`，另加 std 等语义手写对照 | ✅ |

**总结**：4/6 场景达标；2 项未达标均定位到明确代码位置（`strconv.hpp:280-293` 的 `cleaned` 拷贝、`fmt.hpp:581-588` 的无 reserve 逐字符输出），本轮按任务要求只测不改，未做任何实现修改。
