# container 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `9b78edb`；范围 `src/container/container.cpp`（39 行，仅自包含检查）+ `include/go2cpp/container/**`（13 hpp，约 6.9k 行）。
- 重点：拷贝/移动语义、迭代器/句柄稳定性、OOM 异常安全、环形算术。

## 历史缺陷复核（关键）

| 历史 ID | 报告位置 | 当前状态 | 证据 |
|---|---|---|---|
| **D1（P1）`Map` 默认拷贝致 UAF** | 报告 §1 / §0 | **已真修** | `consistent_hash.hpp:105-107` `Map(const Map&)=delete; operator=(const Map&)=delete;`；`:111-125` 移动构造；`:130-160` `Clone()` 重建环指针；commit `41fc04d`「Map non-copyable + Move/Clone ... ASan/UBSan, mutation red」。 |
| **D2（P2）`Ring::Unlink` `n+1` 有符号溢出** | 报告 §1 | **已修** | `ring.hpp:234-245` 先算 `(n + 1) % Len` 再移动，注释明写避免 `n == INT64_MAX`；commit `41fc04d` 标题含「Ring::Unlink unsigned wrap」。 |
| D3（P2）`Element` 可拷贝 | 报告 §1 | **未复核** | `grep "Element(const Element"` 无命中，可能已改为 delete 或签名不同；本轮未逐行确认。 |
| D4（P2）`Add` 异常安全 | 报告 §1 | **未复核** | 未读 `Add` 的插入/回滚路径。 |
| D10（P3）`Map(0)` 语义 | 报告 §1 | 未复核 | — |

## 本次新增

| ID | P | file:line | 缺陷 | 影响 |
|---|---|---|---|---|
| C1 | P3 | `include/go2cpp/container/consistent_hash.hpp:130-160`（`Clone`） | `Clone` 逐个 `m_nodes.find(*node.node)` 再 `push_back`；若 `node.node` 指向的字符串已不在 `copy.m_nodes`（不应发生）则静默跳过该虚拟节点，环规模缩小。 | 不变量依赖 `m_ring` 与 `m_nodes` 同步；无断言。建议 `if (it==end) continue;` 改为断言或计数。 |
| C2 | P3 | `include/go2cpp/container/k_inline_*.hpp` | 报告称 KInline 系列另有审计（`ff1cf42`），本轮未覆盖其 OOM 注入与 copyable contract。 | 证据缺口，非缺陷。 |

## 已验证无问题

- `Map` 移动构造/赋值均 `RebindRingNodes()`，移动后 `other.m_replicas=0`（`:111-125`）。
- `Ring::New(0)` 返回 `nullptr`（Go nil 语义）。
- `Heap` 空堆 `Pop`/`Top` 抛异常，下标访问前置检查（报告 §1 已列）。

## R1 结论

历史 P1/P2 两项**真修**（commit `41fc04d`）；本轮 0 P0/P1/P2，2 个 P3 + 3 项未复核。
