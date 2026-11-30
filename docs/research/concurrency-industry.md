# concurrency 工业源码调研（2026-11-29，HEAD 9e328d7）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 取证：Go 1.27.1 本地 GOROOT、Boost 1.74 本机头逐行核对；folly/brpc/libco 由 Windows
> 侧抓 `master` 原始文件后核对行号（WSL 出网被封）。只回答「抄什么 / 不抄什么」。

## 1. Go runtime · channel（`src/runtime/chan.go`）
URL: https://github.com/golang/go/blob/master/src/runtime/chan.go
`hchan`(:34) 含 `buf/sendx/recvx/recvq/sendq/lock`；`chansend`(:176) 先无锁双读快路径
（`closed==0 && full()` 即返回），再进锁；锁内有等待接收者时 `send`(:318) **绕过缓冲直接交接**；
`chanrecv`(:524)/`recv`(:702) 对称；`closechan`(:414) 持锁置位、摘等待者、允许排空。
抄：两段式快/慢路径、等待者优先、close 先置位再唤醒。不抄：`sudog`/`gopark` 与 GC 耦合。

## 2. Go runtime · M:P:G 调度（`src/runtime/proc.go`）
URL: https://github.com/golang/go/blob/master/src/runtime/proc.go
`runqput`(:7529) 本地队列 + `runnext` 单槽；`runqgrab`(:7713) **偷一半** `n=t-h; n-=n/2`、
批量 256、CAS 提交；`runqsteal`(:7781) 留一个给本 P；`wakep`(:3227) 按需唤醒 M。
抄：runnext、偷一半、CAS 失败重读、按需唤醒。不抄：P/M/G 全状态机与 sysmon
（本项目 scheduler.cpp 已有 8 态，重写只增 ABI 风险）。

## 3. folly · ProducerConsumerQueue（`folly/ProducerConsumerQueue.h`）
URL: https://github.com/facebook/folly/blob/main/folly/ProducerConsumerQueue.h
类自述 wait-free **SPSC** 固定容量；`write`(:111) 只读生产者 `localIndex`，满时刷新私有
`remoteIndexCache`；`read`(:129) 对称；游标单调递增逻辑计数，只在索引时 `& mask`，
满/空可区分且不浪费槽。抄：逻辑计数、远端游标缓存、单侧 cacheline。
不抄：仅 SPSC、无阻塞/关闭/select。

## 4. folly · Futures（`folly/futures/Future.h`）
URL: https://github.com/facebook/folly/blob/main/folly/futures/Future.h
`Future`(:118)、`via(executor)`(:497) 把续体调度到执行器、`thenTry` 统一成功/异常、
`collectAll`(:2309) 批量汇聚且保持输入顺序。抄：回调恰好一次、执行器注入、批量汇聚保序。
不抄：SemiFuture/Executor 类型层次与 `Try` 包装（本项目 FutureState + 调度器 park 已有）。

## 5. brpc · bthread（`src/bthread/task_group.cpp`）
URL: https://github.com/apache/brpc/blob/master/src/bthread/task_group.cpp
每 pthread 一个 `TaskGroup`；`start_background`(:549) 入队唤醒；`ready_to_run_remote`(:870)
跨线程走 `_remote_rq`，用 `_remote_num_nosignal` 合并信号**批量 signal**；`wait_task`(:127)
park 前先 `steal_task`(:133/:141) 再睡。抄：合并唤醒、park 前先偷、私有队列与远端队列分离。
不抄：butex/ParkingLot 全实现（本项目 parking_condition.cpp 已有等价物）。

## 6. libco（`coctx_swap.S` / `co_routine.cpp`）
URL: https://github.com/Tencent/libco/blob/master/coctx_swap.S
`coctx_swap`(:19) 只保存 `rax/rbx/rbp/r12-r15/rsp` 与返回地址（:48-:50 存、:67 恢复）；
`co_resume`(:558)/`co_yield_env`(:597) 对称切换；`pCallStack[128]`(:53) 显式调用栈；
epoll 驱动。抄：最小寄存器集 + 独立栈 + 显式调用栈。不抄：非对称协程 + 线程全局 env。

## 7. Boost.Coroutine2 / Context（本机 `/usr/include/boost` 核对）
URL: https://github.com/boostorg/coroutine2/blob/develop/include/boost/coroutine2/coroutine.hpp
`pull_coroutine`/`push_coroutine` 提供拉/推接口；`pooled_fixedsize_stack.hpp:25` 直接别名
`boost::context::pooled_fixedsize_stack`，按尺寸分级复用栈。抄：栈池按尺寸复用、协程与栈
生命周期解耦。不抄：模板化 stack-allocator 层次与异常跨协程传播。

## 8. 对本模块的三条结论
1. **批量摊薄原子 RMW**：数据面每元素一次 `CAS(m_enqueue)`；folly 私有游标缓存、Go 一次锁内
   批量搬运都指向「一批一次 CAS / 一次锁」——本轮唯一明确缺失的架构项。
2. **唤醒要合并**：brpc `_remote_num_nosignal`、Go `runnext` 都避免每元素一次唤醒；批量 API
   必须批末只唤醒一次。
3. **不重写已有机制**：runnext、偷一半、随机 select、fiber 栈池本仓库均已在（见 gap 文档
   二次滚动），本轮只补批量，不碰调度器状态机。
