# p2p D 阶段：三文件交叉独立审查（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `479ef16`。
> 方法：每轮**换文件 + 换检查项**（协议鉴权 / 并发生命周期 / 解析安全），不复用上一轮
> 视角；只读 `src/p2p/**`，未改生产代码。分级 P0–P3。

## R1 `turn_rfc.cpp` —— 检查项：NONCE / Permission / Refresh 状态码

| 检查项 | 证据 | 结论 |
|---|---|---|
| NONCE 无状态签名 | `turn_rfc.cpp:247-266` HMAC-SHA1(secret, expiry 16hex)；`:280-302` 常量时间比较 + 过期判定 | ✅ 伪造/过期均回 438，服务端不存表 |
| NONCE 与请求主体绑定 | `:247-266` 只含 expiry，不含 username/client IP；`:1046` 只验签名 | **P3-1**：lifetime 内可跨 allocation 重放（RFC 5766 无状态 nonce 允许，风险低） |
| permission IP 粒度/上限 | `:308` key=peer IP；`:826` 每 allocation 上限 32 | ✅ 符合 §8；超上限时的拒绝路径无专项断言（P3-2 测试缺口） |
| Refresh 437/441 | `:1228-1246` 先查 allocation 再比 username | ✅ 状态码与清理顺序正确 |

结论：P0=0 P1=0 P2=0 P3=2；未发现越界/内存错误路径。

## R2 `turn_server.cpp` —— 检查项：Stop / fd 关闭顺序 / 唤醒与竞态

| 检查项 | 证据 | 结论 |
|---|---|---|
| Stop 与 Run 的 join 顺序 | `turn_server.cpp:162-171` 置 stop→WakeRunLoop→join；`:176-183` join 后才关 relay/listen fd | ✅ 无 UAF、无双重关闭 |
| 唤醒丢失 | `:149-156` 写 wake fd；`:253` CloseWakeSocket 在 join 之后 | ✅ Stop 不会永久阻塞 |
| Start/Stop 并发 | `:157` `m_started` 为普通 bool，无锁/原子；头文件未声明线程安全 | **P3-3**：并发 Start/Stop 属未定义用法（文档缺口，非运行期缺陷） |
| allocation 表所有权 | `:176-182` 仅在 join 后清理；Run 内单线程访问 | ✅ |

结论：P0=0 P1=0 P2=0 P3=1；与 `relay_stop` flaky 修复后的 30 轮 0 红一致。

## R3 `stun_message.cpp` —— 检查项：解析边界 / 整数溢出 / 完整性校验

| 检查项 | 证据 | 结论 |
|---|---|---|
| 头部长度 | `stun_message.cpp:805-831` 短包/超 65535/长度字段严格相等/magic cookie | ✅ 先查 `length < 20`，无无符号下溢 |
| 属性边界 | `:841-869` `offset+4`、`offset+len`、padding 三重检查 | ✅ 无越界；len 为 u16，无 32 位溢出 |
| 尾随数据 | `:822` `body_length != length-20` 直接拒绝 | ✅ 严格拒绝（比宽松接受安全） |
| FINGERPRINT / M-I | 解析把 MI/FP 当普通属性（文件头 `:32-38` 明示） | **P3-4**：不校验 FP，伪造包可进入上层；TURN 鉴权仍由 M-I 兜底 |

结论：P0=0 P1=0 P2=0 P3=1；1e5 随机畸形包（`test_turn_rfc_stress`）0 崩溃。

## 总结

- 3 轮 × 3 文件 × 3 套检查项：**P0=0 / P1=0 / P2=0 / P3=4**，均为文档/测试缺口，
  无新增运行期缺陷（因此 ISSUES-LEDGER 不新增条目，P3 已在本文与模块报告登记）。
- 与 `audit-p2p-r1..r3`、`p2p-turn-compliance-review.md` 交叉：无新的 P1/P2 重合或冲突。
- 局限：仍为同一 agent 换文件/检查项，不是独立上下文；作为 delegation depth=0 下的
  替代证据，不能等价于「3 个互不共享上下文的审查 agent」。
