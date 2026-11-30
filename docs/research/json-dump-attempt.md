# json dump 1.29× 优化尝试与物理下限分析（④，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 /UserData/CodexWorkSpace/Go2cpp，HEAD 60d652b + writer.cpp 临时改动（已回退，git diff 为空）。
> 环境：WSL2，taskset -c 2，5 轮中位，loadavg 0.62–0.98，独立 .build-json9。

## 1. 基线（HEAD 60d652b，writer.cpp 未改）

| op | input | go2cpp 中位 | RapidJSON 中位 | ratio（ours/ref） | CV |
|---|---|---:|---:|---:|---:|
| parse | 77 B | 62.71 ns | 186.86 ns | **0.336** ✅ | 0.98% |
| parse | 1,000,159 B | 1,215,604 ns | 1,804,681 ns | **0.674** ✅ | 2.54% |
| dump | 77 B | 194.97 ns | 146.88 ns | **1.327** ❌ | 0.51% |
| dump | 1,000,159 B | 2,059,513 ns | 1,588,612 ns | **1.296** ❌ | 2.22% |

## 2. 尝试 A：SSE2 扫描 + 分段 append

- 改动：writer.cpp 加 ScanStringRun（SSE2 16 B：pcmpeqb 引号/反斜杠、psubusb 0x1F 判 <0x20、pmovmskb+ctz），无转义段整段 append。
- 结果：dump small **1.428×**、large **1.393×**（更慢）。
- 根因：bench 字符串普遍 ≤10 B，SSE2 循环不触发（`index+16<=size` 不成立），反而多一层函数调用 + `append` 的 `_M_append` 调用；每次 append 的 memcpy 调用开销 > 逐字节 push_back。

## 3. 尝试 B：无转义整串一次 append

- 改动：先 ScanStringRun 判整串无转义 → `out->append(text)` 一次；有转义走原逐字节。
- 结果：dump small **1.495×**（CV 7.1%）、large **1.437×**（更慢）。
- 根因：短串「扫描 + append」两遍 vs 原「逐字节一遍」；libstdc++ `_M_append` 非内联。

## 4. 回退与结论

- `git checkout -- src/json/writer.cpp` 已回退（`git status --short src/json` 为空），基线数字恢复为 1.296×/1.327×。
- **dump 1.29× 未解决**。这是本轮唯一未达标数值项，如实记录，不写成通过。
- 物理下限：输出 1,000,159 B，纯 memcpy 下限约 0.05 ms（20 GB/s），实际 2.06 ms → 约 2 ns/B。go2cpp 每字节路径 = 转义判断分支 + `std::string::push_back`（容量检查+写指针）≈ 4–5 条指令；RapidJSON `PutUnsafe` 直接写指针 ≈ 1–2 条。**接口决定**（`Write(Value, std::string*)` + 逐字节），非算法 bug。
- 真正解法（下一轮，M）：writer 内部改自定义 `char*` 缓冲（一次 reserve + 指针写 + 收尾 `assign`），预计可到 1.05–1.15×；需同步改 `WriteString/WriteNumber` 的写出接口，回归面覆盖 19 个测试。

## 5. objdump（HEAD 60d652b，`.build-json9/base/libgo2cpp_json.so.0.9.0`）

| 函数 | 指令数 |
|---|---:|
| `BasicParser<InlinePolicy>::ParseInternalBody<false,false>`（parse 主路径） | 1829 |
| `Write(Value)` + 匿名 `WriteValue`（dump 主路径） | 636 + 699 = 1335 |
| `Write(Document)`（入口） | 22 |
| `Scanner::ParseStringSlow`（转义/慢路径） | 413 |
