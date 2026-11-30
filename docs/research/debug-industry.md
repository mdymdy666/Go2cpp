# debug 模块工业调研：ASan / LSan / Miri

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 阶段①产出。只读上游源码，不引入任何依赖；URL 指向上游文件（main/master）。
> 目的：为「owner 检查零开销」「泄漏检测批量扫描」「资源表读路径」找工业原型。

## 1. AddressSanitizer：分配器内的 owner 追踪

- 文件：compiler-rt/lib/asan/asan_allocator.cpp
- 结构：AsanChunk 持有 alloc_tid / free_tid / chunk_state / alloc_stack。
- 函数：Allocator::Allocate 写入 alloc_tid = AsanThread::GetCurrentThread()；
  Allocator::Deallocate 写 free_tid 并把状态切到 CHUNK_QUARANTINE；
  __asan_get_alloc_stack / __asan_get_free_stack 供外部按 chunk 取栈。
- URL: https://github.com/llvm/llvm-project/blob/main/compiler-rt/lib/asan/asan_allocator.cpp
- 抄什么：
  1. owner 存「线程 id + 序号」而不是裸指针，查询先校验 chunk 存活态，避免 UAF。
  2. 分配/释放各留一份调用栈；本模块已有栈样本表，直接复用 stack_id。
  3. 检查函数自身不分配内存（noexcept、无字符串），可在持锁路径调用。
- 不抄什么：
  1. 影子内存 / redzone：本模块观测的是 C++ 原语对象，无编译器插桩管线。
  2. 全局 quarantine 锁：与「资源表读多写少」目标冲突。
  3. 编译器 pass 注入：本模块坚持宏 + 编译期开关，OFF 时零符号引用。

## 2. LeakSanitizer：批量根扫描与可达性

- 文件：compiler-rt/lib/lsan/lsan_common.cc
- 函数：DoLeakCheck（入口：StopTheWorld → MarkRoots → ScanRangeForPointers → 汇总）、
  MarkRoots（线程栈/寄存器/TLS 根）、ScanRangeForPointers（按机器字扫区间内指针）、
  MarkRuntime（运行时全局根）、StopTheWorld。
- URL: https://github.com/llvm/llvm-project/blob/main/compiler-rt/lib/lsan/lsan_common.cc
- 抄什么：
  1. 两阶段：先标根、再算可达，最后「已分配但不可达」才算泄漏；顺序不可颠倒。
  2. 批量扫描：一次暂停/一次加锁线性扫完，不逐对象回调，避免 N 次锁开销。
  3. 抑制名单 + 只报告前 N 条，防报告风暴（本模块用 max_entries 上限）。
- 不抄什么：
  1. StopTheWorld 全线程停世界：Go2Cpp 调试路径不能暂停业务线程。
  2. 依赖 /proc/self/maps、ptrace、寄存器快照的根枚举：跨平台不可用。
  3. 精确可达性分析：本模块只做「alive 资源 + 无 owner + 超龄」的近似判定并如实标注。

## 3. Rust Miri：执行期未定义行为检测

- 文件：miri/src/machine.rs（Machine trait）、
  miri/src/borrow_tracker/mod.rs（BorrowTracker trait）、
  miri/src/borrow_tracker/stacked_borrows.rs（Stacked Borrows 状态机）。
- 函数：Machine::before_memory_read / before_memory_write（每次内存访问前检查）、
  BorrowTracker::retag（引用重标记）、StackedBorrows::memory_read / memory_written。
- URL: https://github.com/rust-lang/miri/blob/master/src/borrow_tracker/mod.rs
- 抄什么：
  1. 「访问前检查、违规即报」的时序：owner 校验放在加锁/解锁入口，而非事后统计。
  2. 显式状态机 + 确定性错误码，测试可直接断言，不依赖日志文本。
  3. 诊断含「谁在何时以何权限访问」；本模块映射为 owner gid + 事件 seq + 栈样本。
- 不抄什么：
  1. 逐指令解释器开销（Miri 比原生慢 2~3 个数量级），不可进生产热路径。
  2. Tree Borrows 完整树模型：调试原语只需 owner 单值 + 弱校验。
  3. 依赖 MIR 的语义：C++ 侧无等价中间表示。

## 4. 对 Go2Cpp debug 的三条落点

| 落点 | 上游依据 | 本模块设计 | 零开销手段 |
|---|---|---|---|
| owner 检查 | ASan alloc_tid + Miri 访问前检查 | 资源条目加 owner_gid/owner_seq，CheckResourceOwner 三态（match/mismatch/unknown） | GO2CPP_DEBUG_OWNER_CHECK 默认 0；OFF 时断言宏展开 ((void)0) |
| 泄漏批量扫描 | LSan DoLeakCheck 批量 | 一次 shared_lock、reserve 后线性收集，只拷 id/kind/address | 无事件发布、无字符串拷贝、无逐条加锁 |
| 资源表读 | ASan 读 chunk 状态不加锁 | 保留 shared_mutex 读锁；写路径唯一锁；读不升级写 | 读路径无分配、无符号解析 |

## 5. 结论

三条落点均有可直接对标的工业实现：ASan 证明「owner = tid + 存活态校验」成本可压到纳秒级；
LSan 证明泄漏检测应批量扫描而非逐资源回调；Miri 证明「访问前检查」需要显式状态机与错误码。
本轮按此实现 owner 检查与泄漏批量扫描，并把 Miri 的逐指令模型明确列为不采用。
