# container 审计 R3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 目标：验证 `41fc04d` 是否真正消除 UAF（而非只删除拷贝构造留下别的路径），并复核报告矛盾。

## 复核 Map UAF 修复

1. 拷贝路径：`Map(const Map&)=delete`、`operator=(const Map&)=delete`（`consistent_hash.hpp:105-107`）→ 编译期拒绝隐式拷贝。**成立**。
2. 移动路径：`Map(Map&&)` 接管 `m_nodes/m_ring` 后 `RebindRingNodes()`（`:113-121`），被移对象 `m_replicas=0`；`m_ring` 空，析构安全。**成立**。
3. 显式副本：`Clone()` 复制 `m_nodes` 后按 `*node.node` 查找并重绑（`:145-153`）。`m_nodes` 是 `std::set<std::string>`，元素地址稳定，重绑后指针指向副本自身节点。**成立**。
4. 反证：若用户仍能通过 `std::move` 后继续用源对象 → 源 `m_ring` 已空，`Get()` 返回空串，不 UAF。**成立**。
5. 残留：`Clone()` 的 `find` 失败静默跳过（R1-C1），不引入 UAF，只可能缩小环。
- 结论：**P1 真修**，commit `41fc04d`。

## 复核 Ring D2

- `Unlink(n)` 先 `const auto len = Len();`，`n` 取模后再 `Move`（`ring.hpp:237-245`）；`n == INT64_MAX` 时 `(n+1)` 若仍用有符号会溢出，代码用无符号/先模 → 无 UB。
- 未实跑 `n=INT64_MAX` 用例（会执行约 2^63 次迭代，不可测）；仅静态确认。

## 攻击 R2「报告过期」结论

- 报告 §1 明确写「`src`/`include` 只读，以下均记录不修」——这是**当时**的约束，不是错误；但报告未加时效戳（只有顶部一句「时效（2026-11-26）」），读者会误以为当前仍 P1。**矛盾成立**：文档时效管理缺陷。
- 报告 §0 速览表仍写「不达标（1 个 P1 + 3 个 P2）」，与 `41fc04d` 直接冲突。

## 未覆盖

- D3 `Element` 拷贝、D4 `Add` 异常安全、D10 `replicas=0`：本轮未复核，标「未验证」而非「无问题」。

## 收敛判定

**代码收敛**：0 P1（历史 P1 已修）；**文档未收敛**：`module/container.md` §0/§1/§8 仍是旧结论。测试 `1/1` 通过（42 段）。
