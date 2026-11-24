# API 变更记录（API-CHANGELOG）

> 记录 `include/go2cpp/**`（公共头）与 `Go2Cpp-modules/base/*`（复用模块）的公开 API 变更。
> 冻结规则、统计口径与模块清单见 **`docs/reports/t3/api-surface-freeze.md`**。
> 版本遵循语义化版本：**major** = 删除/改名/语义变更；**minor** = 只增；**patch** = 无表面变化。

## 条目模板（复制后填写）

### vX.Y.Z — YYYY-MM-DD — <一句话标题>

- **类型**：新增 / 修改 / 废弃 / 删除（四选一）
- **模块**：`error` / `logging` / `math` / `hash` / `path` / `platform` / `concurrency` / `network` / ...
- **符号**：新增写新签名；删除/改名写旧签名并给出新签名
- **兼容性**：source / binary / behavioral（逐项说明破坏面；无破坏写「无」）
- **迁移**：旧 → 新 的最小替换示例（删除或改名时**必填**；新增可写「无需迁移」）
- **验证**：`api_surface_scan.py` 前后 diff 摘要 + 相关测试命令/结果

## 已发布

### v0.9.0-rc1 — 2026-11-24 — API **冻结候选（RC）**（尚未正式冻结）

- **类型**：冻结候选（基线记录；**验收完全通过后才升 v1.0.0**，此前 API 仍可调整但需记 CHANGELOG）
- **范围**：`include/go2cpp/**`（421 个公共头，433 个 `.hpp` 中排除 12 个内部头）+
  `Go2Cpp-modules/base/{encoding,error,hash,log,math,path,platform}`（44 个头、423 个符号）
- **基线**：**3978 个公开符号** —— 函数 1567 / 类与结构体 1167 / 常量 750 / 枚举 244 /
  别名 209 / 变量 41；HEAD `0ecc57e`，include 子树 `3e8cc01`
- **兼容性**：候选基线，**不构成兼容承诺**；正式冻结见未来的 v1.0.0 条目
- **豁免**：内部头（`detail/`、`*.inc`、`*_internal.hpp`、`*_detail.hpp`）与 6 个 `.h` 转发头不受冻结约束
- **验证**：`python3 scripts/api_surface_scan.py --root . --json /tmp/api_surface.json`
  （期望 `symbols_dedup=3978`；扫描器随提交 `dd41a7e` 入库）

### v0.9.0-rc1 — 2026-11-24 — concurrency：`Channel` 重命名（breaking，重命名 2/3）

- **类型**：修改（重命名 + 语义归属变更；source / binary / behavioral 均 breaking）
- **模块**：`concurrency`
- **符号**：
  - 旧 `go2cpp::Channel<T>` → **`go2cpp::ContextChannel<T>`**
    （头文件 `go2cpp/concurrency/channel.hpp` → `go2cpp/concurrency/context_channel.hpp`）
  - 旧 `go2cpp::FastChannel<T, Cap>` → **`go2cpp::Channel<T, Cap>`**
    （仍在 `go2cpp/concurrency/fast_channel.hpp`）
  - 兼容别名保留（一个迁移周期）：
    `template <typename T, std::size_t Cap = 0> using FastChannel = Channel<T, Cap>;`
  - 随主类改名的派生类型：`ChannelStatus → ContextChannelStatus`、
    `ChannelSendResult → ContextChannelSendResult`、`ChannelRecvResult<T> → ContextChannelRecvResult<T>`、
    `ChannelCloseResult → ContextChannelCloseResult`、`ChannelPtr<T> → ContextChannelPtr<T>`、
    `ChannelStatusName/ChannelStatusMessage/ChannelStatusIsReady → ContextChannelStatus*`
  - **未改名**（仍按原名可用）：`MakeChannel<T>(cap)`（返回 `ContextChannelPtr<T>`）、
    `SendOnlyChannel`/`RecvOnlyChannel`、`AsSendOnly`/`AsRecvOnly`、`SendChecked`/`RecvChecked`、
    `ChannelClosedError`/`ChannelTimeoutError`、`ChannelMigrationBase`、`ChannelDebugSnapshot`、
    `ChannelSpinLock`、`kChannel*` 调试事件
  - 转发头 `go2cpp/channel.hpp` 现在指向 `fast_channel.hpp`（新 `Channel` 公共入口）；
    该头再包含 `context_channel.hpp`，因此旧 `ContextChannel` 仍可见
- **兼容性**：
  - source：**breaking**。所有显式写 `Channel<T>` 的代码现在指**新类型**（编译期容量、
    `TrySend` 返回 `FastStatus`、`Recv` 用输出参数）；要旧行为必须改 `ContextChannel<T>`。
    使用 `auto`/模板推导且不依赖具体类型的调用点通常只需重编译。
  - binary：**breaking**。`Channel<T>` 的 mangled name 随主模板参数变化，旧二进制不能与新库混链。
  - behavioral：`Channel<T>` 不再提供 `SendFor/RecvFor/Select/DoneCase` 与 Context 取消语义；
    这些能力在 `ContextChannel<T>`。
- **迁移**：

  ```cpp
  // 旧：通用通道（阻塞/超时/select/Context）——现名 ContextChannel
  go2cpp::Channel<int> ch(8);                  // 旧代码（重命名前的旧类）
  auto r = ch.SendFor(1, 100ms);

  go2cpp::ContextChannel<int> ch2(8);          // 新写法 1：直接写类型
  auto r2 = ch2.SendFor(1, 100ms);

  auto ch3 = go2cpp::MakeChannel<int>(8);      // 新写法 2：工厂名不变，返回 ContextChannelPtr<int>

  // 旧：数据面无锁通道——现名 Channel
  go2cpp::FastChannel<int, 1024> fast;         // 旧名（兼容别名仍可用）

  go2cpp::Channel<int, 1024> fast2;            // 新写法：同名 Channel
  ```

- **验证**：代码基线为第二步提交 `803731d`（其验证记录：`go2cpp_tests` 0 error 且 checks 全过、
  `fast_channel_test` 400361 checks 0 failures）；文档侧 `grep` 抽查：API 文档中裸 `Channel<T>` 只指
  新 `Channel<T, Cap>`，旧类均写 `ContextChannel`。
