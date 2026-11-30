# T1.2 扩展性实证（2026-11-17，大任务 3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：回答「新增一个后端/传输/存储，需要改几处？」——用户要求「提高扩展性」，
> 先量化现状，再给改进建议。方法：读接口定义 + 派生类计数 + **最小假后端编译验证**。

## 1. 结论总表

| 模块 | 扩展点 | 现状 | 新增后端需改 | 证据 |
|---|---|---|---|---|
| **logging** | `LogSink` 抽象基类 | ✅ **真抽象**：9 个派生（Buffered/File/RotatingFile/Stdout/Stderr/Memory/Callback/RotatingLog） | **0 处库代码**：实现 `LogSink` + 用户自建即可 | `log.hpp:428`；最小假后端 `CountingSink` 语法验证通过 |
| **storage** | `KV` 具体类 | ❌ **非插拔**：`KV::Open` 硬编码单实现；LevelDB 是独立 API 层（`leveldb_kv.hpp` 的 `DB`） | 新增后端需独立类 + 调用方切换（≥2 处：实现 + 调用点） | `kv.hpp:167`、`leveldb_kv.hpp:48` |
| **network** | TCP/TLS/QUIC 编译期分支 | ⚠️ **编译期可选、无运行时工厂**：`Socket` 具体类 + `GO2CPP_WITH_TLS`/`WITH_PICOQUIC` 条件编译 | 新增传输需改 socket/tls/quic 实现 + CMake 开关（≥3 处） | `socket.hpp:29`、`Go2CppOptions.cmake` |
| **tunnel** | `MuxSession` / `RawStream` | ⚠️ 具体类二选一（`raw` 配置切换） | 新增通道类型需改 client/server 装配（≥2 处） | `tunnel/mux.hpp`、`client.cpp` |

## 2. 最小假后端验证（logging）

```cpp
// /tmp/fake_sink.cpp（仅 include 公共头 + 实现 LogSink；命名空间 go2cpp::log）
class CountingSink final : public go2cpp::log::LogSink {
    void Write(const go2cpp::log::LogRecord& record,
               std::string_view formatted) override { ++count_; }
};
```

编译：`g++ -std=c++23 -Iinclude -fsyntax-only /tmp/fake_sink.cpp` → **rc=0**
（首版误用 `go2cpp::logging` 命名空间导致编译失败，已修正——如实记录）。
结论：自定义 Sink **零库改动**（无需注册、无需改 switch/factory），扩展性最好。

## 3. 差距与改进建议（按 ROI）

1. **storage 抽 `KVBackend` 接口**（最高 ROI）：`KV` 作为门面委托到 `KVBackend`
   （Open/Get/Put/Delete/NewIterator），LevelDB 实现同一接口——现有 `KV::Open` 保持兼容。
   工作量 M；收益：可插拔存储（用户明确要「高可扩展」）。
2. **network 抽 `Transport` 接口**：`Dial/Listen/Accept` 三方法，TCP/TLS/QUIC 各实现；
   改动大（M-L），需评估是否值得（当前编译期选择已覆盖主要场景）。
3. **tunnel 通道类型抽象**：把 `MuxSession`/`RawStream` 提升为 `TunnelChannel` 接口
   （Open/Send/Receive/Close），新增通道只需实现接口 + 配置选择。工作量 S-M。
4. **logging 保持现状**（已是良好扩展点）；可补「Sink 注册表」让用户按名字配置（可选，P3）。

## 4. 下一步

- 与 T2.1（public 面收敛）合并排期：抽 `KVBackend` 是唯一「接口级」改动，需单独一轮 + 全量回归；
- network/tunnel 抽象先出设计文档（不改代码），由用户决定是否值得做。
