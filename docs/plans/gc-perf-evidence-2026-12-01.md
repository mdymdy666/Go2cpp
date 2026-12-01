# GC 性能与安全证据（分配计数 / ASan-LSan / 吞吐）

> 线 B · 阶段 2。真树 `feat/isolated` @ `f7201be7`。
> 脚本：`tools/go2cpp-transpile/scripts/gc_perf.sh`——本文所有数字均由它产出、可原样复跑。
> 数据快照：2026-12-01，测前 `cat /proc/loadavg` = `1.00 0.84 0.75`（约定 < 1.5）。

## 1. 结论

- **分配**：`-gc-model` 生成的 gc_ptrs 一次运行执行 **3 次** `operator new`；同一逻辑的手写值语义版 **0 次**。
- **安全**：`-fsanitize=address,leak` 下 shared_ptr 版与值语义版均 **0 报告**；gc_cycle 在生成期被拒绝、无产物。
- **吞吐**：纯所有权（B 组）shared_ptr **31.39 ns/op** vs 值语义 **1.12 ns/op**（值语义为 3.6%，shared_ptr 慢 **28.1×**）；
  端到端（A 组，含 5 次 println）**217.06 vs 190.72 ns/op**，比值 **0.879**。

## 2. 方法

### 2.1 分配计数：为什么用 `operator new` 而不是 malloc hook

| 方案 | 本机可用性 | 覆盖范围 |
|---|---|---|
| `__malloc_hook` / `__free_hook` | 不可用（glibc 2.34 起移除，本机 2.39 无符号） | C 分配 |
| `LD_PRELOAD` + `dlsym(RTLD_NEXT)` | 需改运行方式，静态链接不可用 | 全局 |
| 替换全局 `operator new/delete` | 可用（C++ 标准替换点） | 只 C++ 对象分配 |

采用第三种：`testdata/gc_alloc/new_counter.cpp` 覆盖 `new/new[]/nothrow/aligned` 与全部 `delete` 变体，
程序退出时（`__attribute__((destructor))`）向 stderr 打印 `[gc_alloc] new=N new_bytes=B delete=D`。
它只覆盖 C++ 分配，不会误计 glibc 内部的 stdio/locale malloc；也不需要 `LD_PRELOAD`，静态可复跑。
`baseline.cpp` 使用与生成产物相同的 `<iostream>/<memory>/<string>` 头，实测库启动分配 = 0，
因此表中数字就是业务分配。

### 2.2 ASan/LSan

`g++ -std=c++20 -g -O1 -fsanitize=address,leak <src> -o <bin>`，运行时
`ASAN_OPTIONS=detect_leaks=1:abort_on_error=0`。判据：退出码 0 且 stderr 无 `LeakSanitizer/AddressSanitizer`。
gc_cycle 是负向用例（struct 指针字段自环），`-gc-model` 在生成期 `unsupported` 退出、不落盘；
另用 `cycle_leak.cpp`（手工 shared_ptr 环）验证 LSan 对 RC 环的检出能力。

### 2.3 吞吐

同一段 gc_ptrs 逻辑两种实现：`(a)` `-gc-model` 生成的 shared_ptr 版；`(b)` 手写值语义版（栈对象 + 引用/值传递，零 RC）。
A 组保留 5 次 `println`（cerr 重定向到空 streambuf，不产生终端 I/O）；B 组去掉 I/O、把结果累加进 `volatile` sink，
只测对象创建/传参/返回/销毁。两版都经 `volatile` 函数指针间接调用，防止内联程度不同。
`taskset -c 2` 绑核，每轮 500000 次、共 5 轮，取中位。

## 3. 复跑命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
bash tools/go2cpp-transpile/scripts/gc_perf.sh                    # 基线：期望 checks=9 failures=0
GC_PERF_MUTATION=bare-new     bash tools/go2cpp-transpile/scripts/gc_perf.sh   # 变异 A：期望 shared 3 -> 6
GC_PERF_MUTATION=value-shared bash tools/go2cpp-transpile/scripts/gc_perf.sh   # 变异 B：期望 value 0 -> 3
```

## 4. 数字

### 4.1 分配次数（gc_ptrs）

| 实现 | `operator new` 次数 | 说明 |
|---|---|---|
| 基线（仅 iostream/string） | 0 | 库启动不分配，无需扣减 |
| `-gc-model` shared_ptr 版 | **3** | `p`、`q`、`pair` 各一次 `make_shared`；传参/返回不新分配 |
| 手写值语义版 | **0** | 全部栈对象 |
| 微用例 ptr_local / ptr_param / ptr_return / ptr_field | 1 / 1 / 1 / 2 | 每个 `&T{}` 恰 1 次；两次传参仍只 1 次；嵌套指针字段 2 次 |

即「全量 shared_ptr」相对值语义版多出的业务分配 = **3 次/次逻辑**（本用例 3 个堆对象）。

### 4.2 峰值 RSS（`/usr/bin/time -v`）

| 程序 | Maximum resident |
|---|---|
| baseline / shared / value | 3840 / 3840 / 3840 KB |

三者无差异：对象生命周期短、tcache 立即复用，RSS 由动态库加载主导。**RSS 在本用例不具区分度**，只作安全侧记录。

### 4.3 吞吐（taskset -c 2，5 轮中位，500000 次/轮）

| 组 | shared_ptr | 值语义 | 比值（值/shared） |
|---|---|---|---|
| A 组：含 5 次 println | 217.06 ns/op | 190.72 ns/op | **0.879**（快 1.14×） |
| B 组：纯所有权、无 I/O | 31.39 ns/op | 1.12 ns/op | **0.036**（快 **28.1×**） |

A 组跨 5 次运行波动 0.74–0.88（iostream 格式化约 190 ns 主导，掩盖 RC 成本）；
B 组跨 5 次运行稳定在 27.4–28.2×。

### 4.4 LSan

| 目标 | 结果 | 结论 |
|---|---|---|
| gc_ptrs shared_ptr | exit 0，无报告 | **0 leaked** |
| value_semantics | exit 0，无报告 | **0 leaked** |
| gc_cycle | 生成期 `unsupported: 循环引用`，无产物 | 不可运行，也无泄漏 |
| cycle_leak（手工 RC 环） | `SUMMARY: AddressSanitizer: 80 byte(s) leaked in 2 allocation(s)` | LSan **能**检出 shared_ptr 环 |

## 5. 变异（红 / 还原绿）

| 变异 | 红（改坏后） | 绿（还原后） |
|---|---|---|
| A：`make_shared<T>(T{...})` → `shared_ptr<T>(new T{...})` | shared 分配 **3 → 6**，脚本 PASS「变异 red」 | 回到 3，`checks=9 failures=0` |
| B：值语义版改用 shared_ptr（`value_shared_variant.cpp`） | value 分配 **0 → 3** | 回到 0，`checks=9 failures=0` |

变异 A 下 LSan 仍 0 报告——裸 `new` 立即交给 shared_ptr，生命周期不变；
只有分配计数桩看到 3→6。这正是选 `operator new` 计数而非只靠 LSan 的理由。

## 6. 边界：shared_ptr 版只作对照

**shared_ptr 版是用户明确禁止的「全量 RC」方向，仅作对照，不是推荐路径。**
保留它的价值：① 证明「全量 RC」可行但代价明确（纯所有权慢 28×，且环必须生成期拒绝）；
② 作为分类策略的负向基线，防止后续优化偷换成「全量 RC 也算达标」。

**分类策略的收益以值语义版为上限参考**：值语义版能成立的前提是「指针不逃逸、不共享」，
这是分类/逃逸分析能证明的最理想子集；真实程序里只有一部分 `*T` 满足，故 28× 是**上限**（最好情况），
不是平均数。端到端 A 组的 1.14× 则说明：I/O 密集路径上 RC 会被稀释，收益要看可分类比例与热路径构成。

## 7. 踩坑（预期 vs 实际）

- 预期「LSan 对 shared_ptr 环视而不见（计数非零 = 仍可达）」；实际 LSan 按**不可达**判定，环整体不可达 → 报 80 bytes / 2 objects。
- 预期「`make_shared` 改裸 `new` 会让 LSan 报泄漏」；实际仍 0 报告（对象照样释放），只有计数桩看到 3→6。
- 预期端到端差距接近纯所有权 28×；实际仅 1.14×，因为每次 println 的 iostream 格式化约 190 ns。
- 预期 RSS 能区分两种实现；实际都是 3840 KB（短生命周期 + tcache 复用）。
- 写微用例时 `q.N++` 被 `-gc-model` 拒绝（`IncDecStmt` 未覆盖），改成 `q.N += 1` 才生成。
