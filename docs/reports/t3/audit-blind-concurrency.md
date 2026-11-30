# concurrency 独立盲复核（D-1 补强）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。复核者：blind-auditor（新 agent，未参与批 1）。方法：只读批 1 结论后，自行读 `fast_channel.hpp` 的 `Send`/`ParkAsSender`/`Close`、`scheduler.cpp` 的唤醒策略、`parking_condition.cpp` 的 park/notify 路径；未跑测试。

## 一、独立清单（P0/P1/P2）

| ID | file:line | 缺陷 | P |
|---|---|---|---|
| CB-1 | `include/go2cpp/concurrency/fast_channel.hpp:717-748`（`FastChannel::Send`）与 `:1719-1740`（`ParkAsSender`） | 关闭竞态下 `ParkAsSender` 走 `node->closed` 分支，直接释放节点，`node->value` 中的值被销毁且未交还调用方；但返回 `kClosed`（未发送），与 `kOk`（已接收）可区分。批 1 引用的 `:313-357` 是 `FastSpscChannel::Send`（无 `ParkAsSender`），**行号与实现错配** | P3 |
| CB-2 | `src/concurrency/scheduler.cpp:4305/4421/4513/4898/5002/5213` | `wake_policy` 读端用 `relaxed`，`set_wake_policy`（`:5421-5425`）用 `release`；切换瞬间不同唤醒路径可能读到不同策略。无内存安全影响，只影响 A/B 对比与回归定位 | P3 |
| CB-3 | `include/go2cpp/concurrency/fast_channel.hpp:313` | 注释只写“满/空时 park”，未声明手动 Fiber/无 Scheduler 时返回 `kUnsupported` | P3 |

P0=0，P1=0。

## 二、与批 1 对比

- **批 1 遗漏：0 条**。未发现批 1 未覆盖的 P0/P1。
- **批 1 误报：1 条（影响描述层面）**。CON-1 说“调用方无法区分已接收与被丢弃”不成立：`ParkAsSender` 的 closed 分支返回 `kClosed`，调用方明确知道未发送；`kOk` 才代表值已交付。真正的丢弃点在被批 1 错配到的另一个实现（`FastChannel`，`:1700` 起），不是它引用的 `FastSpscChannel::Send`（`:313-357`，该函数用 `Push(T&)`，成功即返回，失败不 move 值）。
- **评级偏高**：CON-2 从 P2 降为 P3——`release` store + `relaxed` load 只会短暂混用策略，无 UAF/数据竞争。
- **批 1 判 P1=0 是否成立：成立**。核实 C-01 已修：`fast_channel.hpp:276-279`/`:631-633` 析构 `Close()+DestroyBuffered()`，`Close()`（`:414-420`）不清缓冲；`parking_condition.cpp:700-730` 的 notify-before-park 有显式 permit 消费，无丢失唤醒。

## 三、结论

独立复核也未发现 P1（本模块 D-1 严格性满足）。批 1 的 P1=0 可采纳；CON-1 应改写为“关闭时 `ParkAsSender` 丢弃排队值，但返回 `kClosed` 可区分”并改正行号（P3）。
