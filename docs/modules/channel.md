# 模块文档：Channel<T, Cap>

> 状态：**现行**（2026-11-24 重命名后）。基线工作树 `/UserData/CodexWorkSpace/Go2cpp`，
> 分支 `feat/isolated`。
> 源码：`include/go2cpp/concurrency/channel_data_plane.hpp`；公共入口转发头
> `include/go2cpp/channel.hpp`（include `channel_data_plane.hpp`）。
> **命名变更（2026-11-24，`803731d` + 2026-11-29 step 3/3）**：旧
> `FastChannel<T, Cap>` 已重命名为 **`Channel<T, Cap>`**；step 3 起**兼容别名已删除**、
> 实现文件由旧名改名为 `channel_data_plane.hpp`（BREAKING：迁移请改
> 类型名与 include 路径）。单锁对照类 `ChannelLockBaseline` 同步改名为 `ChannelLockBaseline`。
> 旧 `Channel<T>`（Go 语义）已重命名为 `ContextChannel<T>`，其文档见
> [`context-channel.md`](context-channel.md)。
> 本文只讲新 `Channel`；容量语义、背压与选型见 [`bounded-queue.md`](bounded-queue.md)，
> 同线程零锁版本见 [`fiber-channel.md`](fiber-channel.md)。
> 行号会随提交漂移：下表 `file:line` 以当前树为基线；若与当前树不符，按同行的符号名
> `git grep -n '<符号>' -- include/go2cpp/concurrency/channel_data_plane.hpp` 定位。

## 1. 定位

`Channel<T, Cap>` 是**数据面**通道：容量在编译期固定（`Cap`），槽位随对象内联，
稳态收发不分配堆内存；面向「固定容量 + 高吞吐 + 不需要 Context 取消/超时」的场景。
它是旧名 `FastChannel` 的新名字（旧名与兼容别名已于 step 3 删除），不是 Go `chan T` 的完整对应物——Go 的
`Context`/超时/`MakeChannel` 运行期容量语义在 [`context-channel.md`](context-channel.md)。

三套实现同处一个头：

| 类型 | 位置 | 热路径 | 适用 |
|---|---|---|---|
| `Channel<T, Cap>` | `channel_data_plane.hpp:607` | Vyukov 有界 MPMC ring（`Cap > 0`）；`Cap == 0` 为锁内直接交接 | 多生产者/多消费者数据面 |
| `Channel<T, 1>` | `channel_data_plane.hpp:2522` | 复用单锁 `ChannelLockBaseline<T, 1>`（Vyukov 队列要求 `Cap >= 2`） | 容量恰为 1 |
| `FastSpscChannel<T, Cap>` | `channel_data_plane.hpp:258` | SPSC 无锁 ring | 严格 1 生产者 + 1 消费者 |

`Channel<T, Cap>` 满足 `channel_base.hpp` 的 `Send/TrySend/Recv/TryRecv/Close` 能力契约
（`tests/concurrency/test_channel_data_plane.cpp:39-58` 有编译期 `static_assert`）。

## 2. 容量语义

- `Cap == 0`：**rendezvous**，发送方等到接收方就位才返回，不存元素；
- `Cap > 0`：**有界 FIFO**，最多缓冲 `Cap` 条；满时 `Send` 先自旋、再 park，
  `TrySend` 立即返回 `kWouldBlock`；
- `Capacity()` 是编译期常量（`channel_data_plane.hpp:638`），没有运行期扩容；
- `Close()` 只禁止新发送；缓冲中的值仍可被 `Recv` 取完，之后返回 `kClosed`
  （关闭后 `Recv` 写零值，故 `T` 需 nothrow default constructible）。

容量怎么选、`TrySend` 的背压/丢弃策略见 [`bounded-queue.md`](bounded-queue.md) §1–§2。

## 3. API 一览

| API | 位置 | 说明 |
|---|---|---|
| `Channel()` / `~Channel()` | `channel_data_plane.hpp:621`、`:629` | 构造即编译期容量；析构调用 `Close()` 并回收环内元素 |
| `Capacity()` | `:638` | 返回 `Cap`（编译期常量） |
| `TrySend(T)` | `:641` | 非阻塞；`kOk` / `kWouldBlock` / `kClosed` |
| `TryRecv(T&)` | `:664` | 非阻塞；空 `kWouldBlock`；关闭排空后写零值并 `kClosed` |
| `Send(T)` | `:718` | 满时先自旋、再 park；关闭返回 `kClosed` |
| `Recv(T&)` | `:757` | 空时先自旋、再 park；关闭排空后写零值并 `kClosed` |
| `Close()` | `:822` | `noexcept`、幂等；唤醒全部等待者，不清缓冲 |
| `IsClosed()` | `:875` | 关闭标记 |
| `Len()` | `:880` | 当前元素数（瞬时值，不能当流控账本） |
| `FastStatus` | `:44-53` | `kOk` / `kWouldBlock` / `kClosed` / `kUnsupported`；用 `FastOk(status)` 判成功 |
| `RecvCase` / `SendCase` | `:2576`、`:2669` | 新 `Channel` 的 Select 重载 |

注意：`FastStatus` 是枚举，没有成员函数 `Ok()`；判成功用 `FastOk(status)` 或直接比较。

**Select 集成**：`RecvCase(std::shared_ptr<Channel<T, Cap>>)` /
`SendCase(std::shared_ptr<Channel<T, Cap>>, T)` 与 `ContextChannel` 版本同名同语义，
复用同一个 `SelectCase` / `Select` 主循环；不可复制 `T` 标记 `unsupported`。
单赢家由 `detail::SelectWaitState::TrySelect/TrySelectPair` 保证，与旧通道一致。

## 4. 使用示例

```cpp
#include "go2cpp/channel.hpp"

go2cpp::Channel<int, 64> jobs;            // 编译期容量 64，槽位随对象内联
if (go2cpp::FastOk(jobs.TrySend(1))) {    // 满时返回 kWouldBlock
  // 已入队
}

int value = 0;
auto status = jobs.Recv(value);           // 空则 park；关闭排空后 kClosed
if (status == go2cpp::FastStatus::kClosed) {
  // 消费者退出
}
```

类型约束：`T` 必须 nothrow move constructible / move assignable /
default constructible / destructible（`channel_data_plane.hpp:610-620` 的 `static_assert`）。

## 5. 测试与基准

- 功能/并发：`tests/concurrency/test_channel_data_plane.cpp`（`Channel<int, 0/1/4>` 契约、
  FIFO、close 排空、1P1C/4P3C、Fiber×Thread 四种组合、5 个真实场景）；
- 基准：`tests/concurrency/bench_channel_data_plane.cpp`（`fast-cap0/64/1024`、
  `fiber-fast-*`、`fast-try-1T`）；2026-11-17 复测数据见
  [`context-channel.md`](context-channel.md) §5.2.1；
- CMake 目标：`go2cpp_channel_data_plane_test`、`go2cpp_channel_data_plane_bench`。

## 6. 相关文档

- [`bounded-queue.md`](bounded-queue.md) —— 容量语义、`TrySend` 背压与选型；
- [`context-channel.md`](context-channel.md) —— Go 语义的 `ContextChannel` / `Select`；
- [`fiber-channel.md`](fiber-channel.md) —— 同 Scheduler 线程内的零锁 `FiberChannel`；
- [`../API-CHANGELOG.md`](../API-CHANGELOG.md) —— 命名变更与迁移示例；
- `include/go2cpp/channel.hpp` —— 公共转发头（新 `Channel` 入口，同时可见 `ContextChannel`）。

## 7. 变更记录

| 日期 | 变更 |
|---|---|
| 2026-11-29 | step 3/3：删除 `using FastChannel = ...` 兼容别名；实现文件由旧名改为 `channel_data_plane.hpp`；`FastChannelLock` → `ChannelLockBaseline`；测试/基准文件与 CMake target 同步改名（BREAKING） |
| 2026-11-24 | `FastChannel<T, Cap>` → `Channel<T, Cap>`（`803731d`）；本文新建，承接原 `channel.md` 对新类的内容；原 `channel.md` 重命名为 `context-channel.md`（F8） |
