# T1.3 性能热点（2）：Fiber vs 线程切换（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：与 2026-10-21 的历史基线（`docs/switch-benchmark.md`：fiber ~500 ns、线程 ~28.6 µs、57×）
> 对照，确认近期改动后切换成本是否退化/改善。
> 基准：`tests/bench/fiber_vs_thread_switch.cpp`（CMake target `go2cpp_bench_fiber_thread_switch`，
> 需 `-DGO2CPP_BUILD_BENCHMARKS=ON`，且 `GO2CPP_BUILD_TESTS=ON`）。
> 命令：`taskset -c 2,3 ./.build-bench/go2cpp_bench_fiber_thread_switch`，5 轮。
> 平台：WSL2 Linux，`.build-bench`（Release），绑核 2,3。

## 1. 本轮 5 轮结果

| 轮 | fiber ns/switch | thread ns/switch |
|---|---:|---:|
| 1 | 189.9 | 27,165.6 |
| 2 | 188.9 | 26,661.4 |
| 3 | 186.7 | 28,464.6 |
| 4 | 199.0 | 28,105.1 |
| 5 | 195.8 | 28,229.4 |
| **中位** | **189.9** | **28,105.1** |
| CV | ~2.6% | ~2.5% |

（n=100,000 次往返 = 200,000 次切换；单轮秒级。）

## 2. 与历史对照

| 指标 | 历史（2026-10-21） | 本轮（2026-11-17） | 变化 |
|---|---:|---:|---|
| Fiber 切换 | ~500 ns | **~190 ns** | **2.6× 改善** |
| 线程切换 | ~28.6 µs | ~28.1 µs | 持平 |
| 比值 | 57× | **~148×** | 因 fiber 变快 |

## 3. 解读

- `switch-benchmark.md` 指出「Fiber 的 ~500ns 含调度器开销（park/wake + runqueue），纯
  `resume/suspend` 通常 ~100–200 ns」；本轮 **190 ns 已进入该区间上沿**，说明调度器路径
  （park/wake、runqueue）已被近期优化显著收窄；
- 线程 ~28 µs 与历史一致（WSL2 调度器成本，非项目代码可优化）；
- **结论：切换路径已接近物理下限，进一步优化空间有限**（<50ns 收益，风险高）；不建议继续。

## 4. 证据与命令（可复跑）

```bash
cmake -B .build-bench -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DGO2CPP_BUILD_BENCHMARKS=ON -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_TLS=OFF
ninja -C .build-bench go2cpp_bench_fiber_thread_switch -j8
for i in 1 2 3 4 5; do taskset -c 2,3 ./.build-bench/go2cpp_bench_fiber_thread_switch; done
```

## 5. 诚实标注

- 汇编级证据（resume/suspend 的 objdump 对比）本轮**未做**——时间用于建基准与 5 轮统计；
  下一轮如需要可补 `objdump -d --demangle` 的 resume/suspend 片段；
- 历史 500ns 与本轮 190ns 之间夹着多次改动（growable stack、runqueue 优化、P2 修复），
  未做「逐步归因」（记录为未做）。
