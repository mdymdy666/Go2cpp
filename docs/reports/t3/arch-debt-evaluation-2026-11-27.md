# 架构债评估（C12 / C14 / C15 / C16 / C17）2026-11-27

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`｜分支 `feat/isolated`｜HEAD `7ab6593`。
> 背景：`ISSUES-LEDGER` 5 项架构债原标「不修」；按台账「完成口径②」改为**评估 + 决策**（决策=暂不修，给触发条件与最小切口）。
> 全部量化数字为 2026-11-27 对当前 HEAD 的 `grep` 实测（命令附文末），非旧报告转述。

## 总表

| 项 | 模块 | 现状（一句话） | 量化 | 改造方案 | 工作量 | 风险 | 触发条件（何时该做） | 决策 |
|---|---|---|---|---|---|---|---|---|
| C12 | storage | `KV` 已 pimpl，但**后端选择硬编码**在 `Impl` 内，无 `IStorageBackend` | 23 个文件引用 `storage/kv.hpp` | 抽 `IStorageBackend`（Get/Put/Scan/Batch）+ 工厂注入 | 3–5 人日 | 动 pimpl 内部，API 可不变 | 新增第 4 种后端，或需用户自定义后端 | **暂不修** |
| C14 | network | HTTP/2 帧分派 20 处 `switch/case`；HTTP/1 无 Transport 缝 | 20 处分派点 | 帧处理器注册表（`map<type, handler>`）+ HTTP/1 Transport 抽象 | 3–4 人日 | 帧路径高频，改错影响大 | 新增帧类型，或 HTTP/1 需可插拔 TLS 流 | **暂不修** |
| C15 | p2p | `P2PChannel` pimpl 无虚接口；换绑**硬编码** `UdpTransport` | 26 处 `UdpTransport` 引用 | `ITransport` 虚接口 + 构造注入 | 2–3 人日 | 与打洞状态机耦合 | 需要 TCP/QUIC/WebRTC 传输 | **暂不修** |
| C16 | distributed | `MetadataStore` 无存储后端抽象 | 48 处 `MetadataStore` 引用 | `IMetadataStore` + 工厂（内存/文件/etcd） | 2–3 人日 | 新代码暂停中，动它违背当前指令 | 恢复 distributed 开发或需 etcd 后端 | **暂不修**（且新代码暂停） |
| C17 | concurrency | `WakePolicy` 15 处内联判断未收敛 | 22 处 `WakePolicy` 引用 | 抽象为策略对象/统一谓词函数 | 1–2 人日 | 唤醒路径是热路径，需逐调用点重测 | 新增唤醒策略或需运行时切换 | **暂不修** |

## 逐项说明

### C12 storage：`KV` 有 pimpl，但后端不抽象
- **现状**：`class KV`（`include/go2cpp/storage/kv.hpp:168`）+ `class Impl`（`:290`）已是 pimpl，公共 API 稳定；问题在 `Impl` 内部按配置**直接分支**到 MemTable/WAL/LevelDB 实现，没有统一的 `IStorageBackend` 接口——新增后端必须改 `Impl` 与配置解析两处。
- **为什么是债**：后端数量增长时改动点线性增加；无法让外部实现自定义后端。
- **最小切口（若要做）**：先只加 `IStorageBackend` 头文件 + 把 LevelDB 后端适配成第一个实现（不动其它），验证接口够用后再迁 MemTable。
- **不修理由**：当前 3 个后端已覆盖部署场景，无第 4 种需求；pimpl 已隔离 API 影响。

### C14 network：HTTP/2 帧分派散在 20 处
- **现状**：帧类型分派以 `switch (type)` / `case FrameType` 形式散落（20 处，`include/go2cpp/network/http2/**` 与 `src/network/http2/**`）；新增帧类型要改多处，漏改会静默丢弃。
- **最小切口**：把「帧类型 → 处理器」集中到一张 `std::array`/`map`，保留既有 switch 作为 fallback，先消除「漏改」风险。
- **不修理由**：HTTP/2 帧类型集已稳定（RFC 7540/9113），无新增预期。

### C15 p2p：换绑硬编码 `UdpTransport`
- **现状**：`P2PChannel` 以 pimpl 暴露，但内部直接构造 `UdpTransport`（26 处引用）；想换 TCP/QUIC 必须改 `P2PChannel` 内部。
- **最小切口**：构造参数加可选的 `std::shared_ptr<ITransport>`，默认仍用 `UdpTransport`（向后兼容），只改一处。
- **不修理由**：p2p 场景（打洞/中继）本质是 UDP；换传输是产品级需求，当前无。

### C16 distributed：`MetadataStore` 无抽象
- **现状**：48 处引用，直接依赖内存实现；新增后端要改 11 处构造点。
- **不修理由**：**用户指令 distributed 新代码暂停**（`FencingGuard` 已 revert `d39f660`），此债在恢复开发前不应动。

### C17 concurrency：`WakePolicy` 内联 15 处
- **现状**：22 处引用、15 处内联判断（`include/go2cpp/concurrency` + `src/concurrency`）；策略分散，新增策略要逐处改。
- **最小切口**：先加一个 `WakePolicy::ShouldWake(...)` 统一谓词，把 15 处内联调用改为调它（行为不变），后续再抽象成对象。
- **不修理由**：唤醒是调度器热路径（`fast_channel` 400k checks 覆盖），重构需逐点性能复测；当前无新增策略需求。

## 结论

- **5 项均不是功能缺陷、不是性能瓶颈**，是「扩展性/可维护性」层面的债；不阻塞 T3 验收（验收口径含「记录不修」）。
- **决策：暂不修**，理由与触发条件见总表；每项都给了**最小切口**（可 0.5–1 人日先做「接口头文件 + 1 个实现」，不改行为），供后续单独立项。
- **建议**：等出现明确需求（第 4 种后端/新帧类型/非 UDP 传输/distributed 恢复/新唤醒策略）时，按总表「最小切口」立项，避免为抽象而抽象。

## 量化命令（可复跑）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
grep -rln 'storage/kv.hpp' src include tests | wc -l                 # 23 (C12)
grep -rn 'switch (type)\|case FrameType' include/go2cpp/network/http2 src/network/http2 | wc -l  # 20 (C14)
grep -rn 'UdpTransport' include/go2cpp/p2p src/p2p | wc -l           # 26 (C15)
grep -rn 'MetadataStore' src/distributed include/go2cpp/distributed | wc -l  # 48 (C16)
grep -rn 'WakePolicy' include/go2cpp/concurrency src/concurrency | wc -l     # 22 (C17)
```
