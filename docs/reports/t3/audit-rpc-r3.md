# rpc D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`feat/isolated` @ `2e1c4b8`。目标：推翻 r1 的 P1=0 与 r2 的「无称已修实未修」；为每条 P2 造反例。

## 对 r1 结论的挑战

| r1 项 | 构造的反例 | 结果 |
|---|---|---|
| R-1 AddConnection/Stop（P2 待复核） | 起 WebSocket Transport 外部线程反复 `AddConnection`，同时 `Stop()` | **未闭环**：只读预算下未读完 `server.cpp:890-960`，无法证明锁覆盖；不升级也不撤销，维持「待复核 P2」 |
| R-2 服务对象裸指针（P2） | 注册服务 → 销毁服务对象 → 调用方法 | **成立**：`registry.hpp` 只存 `void*`，handler 调用是 UAF（崩溃/数据损坏）。是否升级 P1？报告已把它定为「文档化契约」，且 `server.hpp:174` 有声明 → 维持 **P2**（契约违约而非实现缺陷） |
| R-3 JoinReader 超时 detach（P2） | 自定义 Transport：`Close()` 不唤醒 `read`，`read` 阻塞 10 s | **成立**：`~Client` 2 s 后 detach 返回，读线程 + fd 存活到 read 返回；`Connection` 由 shared_ptr 保活，**不 UAF**。维持 P2（资源泄漏，非内存安全） |
| R-4 超时/响应窗口（P3） | 响应到达与 `FinishTimedOutCall` 竞速 | 错误码归属错误，响应仍被丢弃、不串线 → 维持 P3 |
| R-5 流超时驻留（P3） | `Next` 超时后不 Finish，服务端持续推 | 内存有界（1024 帧/16 MiB 后自 Cancel）→ 维持 P3 |

## 对 r2 结论的挑战

- r2 称「无称已修实未修」：复核 D1/D7/D14/D17 四点均在 HEAD，**成立**。
- r2 称「§10 未同步 D7/D14 已修」：成立（§10 第 3/4 项仍写需修）。
- r2 称「§9 把间接覆盖计入 100%」：成立（§11 未做项自认 3 项间接）。

## 新发现（对抗中产生）

- **A-1（P3）**：`protocol.cpp:34-40` 的 `Writer::Bytes` 对 `nullptr` 从「UB」改成「直接 return」——如果未来有内部路径传 `nullptr, size>0`，会产出**声明长度与 payload 不一致**的帧（长度字段已写、数据未写），从「崩溃」变成「静默截断」。当前公开入口（`server.cpp:1090`、`:259`）已拦截，无可触发路径；建议 `Bytes` 改为「写零字节并置错误位」，或在 `EncodeStreamData` 里先校验。
- **A-2（P3）**：`m_timeout_ms` 原子化解决了 data race，但一次调用中途 `set_timeout` 会让同一调用的等待循环读到两个不同 deadline（`client.cpp:360-365` 每次重算 remaining）。与「仅影响之后发起的调用」注释不符；非 UB，属语义小瑕疵。

## 未覆盖分支（如实）

1. `WebSocketTransport`（C38 wss 竞态已修）未复核其锁与连接生命周期。
2. Windows 路径（`transport.cpp` 的 Winsock/`WSAPoll` 分支）未读，无实机证据。
3. 未跑 TSan；R-1 的 `AddConnection`/`Stop` 竞态需要 TSan 或压力循环才能证伪。
4. 未跑 `test_rpc_api_surface`（174 checks）复验 D1/D7/D14/D17。

## 结论

**P1=0 复核成立**：r1 的 P2×3 无一升级，R-2 的 UAF 属文档化契约违约（报告已声明）；A-1/A-2 为 P3。**收敛判定：是**（三轮 P1=0），但 R-1 仍是「待复核」而非「已确认安全」，下轮须用 TSan + 压力用例闭环。
