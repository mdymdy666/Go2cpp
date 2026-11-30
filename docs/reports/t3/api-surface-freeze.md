# T3 · 公开 API 表面清单与 v0.9.0-rc1 **冻结候选**声明

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **真树**：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
> **分支**：`feat/isolated` · **扫描基线 HEAD**：`0ecc57e`（`git log -1` 复核于 2026-11-24 16:10:53 +0800）
> **产物提交**：`dd41a7e`（仅新增 `docs/` 两文件与 `scripts/api_surface_scan.py`，include 子树未变）
> **include 子树**：`3e8cc01`（`git rev-parse HEAD:include/go2cpp`，扫描前后一致）
> **HEAD 漂移**：撰写时 HEAD `79f68c4`（后续提交只改 `docs/`）；清单以 include 子树 `3e8cc01` 为准
> **扫描日期**：2026-11-24 · **只读**（未编译全量、未改 `src/`/`include/`、未 commit）
> **修正重扫**：2026-11-26（HEAD `c025f6d`）——扫描器 `INTERNAL_NS` 排除 `kinline_detail`/
> `kinline_test_hook`，基线 3978 → **4007**；这是 **v0.9.0-rc1 候选基线**更新，**不是 v1.0.0 冻结**（§9.1）

## 1. 冻结范围

- **公共头**：`include/go2cpp/**/*.hpp` —— 445 个 `.hpp`，扫描 433 个，排除 12 个内部头
  （§3；2026-11-26 修正口径：实际扫描 433 个）。
- **已打包复用模块**：`/UserData/CodexWorkSpace/Go2Cpp-modules/base/*` 的 7 个包：
  `encoding` / `error` / `hash` / `log` / `math` / `path` / `platform`（`log` 即项目 `logging` 模块）。
- **不在范围**：6 个纯转发 `.h`（`address/bytearray/http/socket/sse/websocket.h`）、`src/`、`tests/`、
  `third_party/`、内部头（`detail/`、`*.inc`、`*_internal.hpp`、`*_detail.hpp`）。

## 2. 冻结规则

1. **公开符号只增不改**：可新增函数/类/别名/常量，可新增重载与默认参数；已有签名与语义
   （参数顺序、默认值生效结果、异常/错误码语义）不得改变。
2. **删除 / 改名需 major 版本 + 迁移说明**：先标 `[[deprecated("...")]]` 保留至少一个 minor，
   再到 `v2.0.0` 删除；`docs/API-CHANGELOG.md` 必须给出「旧 → 新」映射与最小迁移示例。
3. **内部头不在冻结范围**：`detail/`、`*.inc`、`*_internal.hpp`、`*_detail.hpp` 可自由重构；
   但其类型不得出现在公共签名中，避免内部实现变成事实 API。

**声明（候选，非正式冻结）**：**待验收完全通过（用户确认）后**，本清单内的 **4007** 个公开符号（2026-11-26 修正口径，见 §9.1）才构成源码兼容契约；在此之前为 `v0.9.0-rc1` 候选基线，公开 API 仍可调整（须记 `docs/API-CHANGELOG.md`）。规则 ①②③ 对
`include/go2cpp/**` 与 `Go2Cpp-modules/base/*` 同时生效。

## 3. 统计口径（可审计）

- **符号**：`namespace go2cpp` 下的**命名空间级**声明 —— 函数、类/结构体、枚举、`using`/`typedef`
  别名、常量/变量。
- **计数**：类/枚举整体计 1（public 成员随类型冻结，不单列）；函数按重载分别计，同一函数的
  「声明 + 内联定义」合并为 1；`Class::Method` 类外成员定义不计（已随类计入）；
  `extern "C"` 全局函数不计（不在 `namespace go2cpp` 内）。
- **排除**：12 个内部头 —— `bento/app/detail/retry.hpp`、`cache/detail/{bucket_map,hash,intrusive,
  sketch,time_wheel}.hpp`、`compress/detail/{constants,reader_engine,writer_engine}.hpp`、
  `concurrency/detail/context_backend.hpp`、`detail/context_backend.hpp`、`p2p/detail/socket_compat.hpp`；
  另排除嵌套 `detail/internal/impl/private/testing`（以及公开头内的实现细节
  `kinline_detail`、测试钩子 `kinline_test_hook`，2026-11-26 起）命名空间与匿名命名空间。
- **对拍**：7 个自包含公共头与 `clang++ 18 -Xclang -ast-dump=json` 逐项比对，function/class/enum/alias
  计数全等（math、rand、legacy、code、log、path、hash；constant↔variable 仅分类标签差异）；
  同一输入重复运行输出 `sha256` 相同（`75ef549c…`）。

## 4. 分类清单（模块 → 公开符号数）

| 模块 | 头文件 | 函数 | 类/结构体 | 枚举 | 别名 | 常量 | 变量 | 合计 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| `bento` | 50 | 195 | 201 | 70 | 17 | 208 | 1 | **692** |
| `go` | 16 | 241 | 54 | 1 | 24 | 88 | 3 | **411** |
| `media` | 25 | 118 | 124 | 36 | 11 | 82 | 12 | **383** |
| `network` | 24 | 94 | 87 | 27 | 37 | 20 | 2 | **267** |
| `os` | 27 | 93 | 104 | 17 | 5 | 17 | 4 | **240** |
| `concurrency` | 23 | 66 | 76 | 20 | 42 | 4 | 0 | **208** |
| `debug` | 15 | 97 | 42 | 11 | 10 | 48 | 0 | **208** |
| `tools` | 13 | 133 | 43 | 0 | 7 | 9 | 2 | **194** |
| `app` | 14 | 43 | 48 | 11 | 15 | 36 | 3 | **156** |
| `p2p` | 13 | 29 | 42 | 10 | 1 | 58 | 2 | **142** |
| `error` | 9 | 63 | 29 | 5 | 5 | 18 | 1 | **121** |
| `distributed` | 11 | 30 | 36 | 3 | 4 | 19 | 0 | **92** |
| `math` | 2 | 56 | 5 | 0 | 2 | 28 | 0 | **91** |
| `json` | 20 | 31 | 25 | 6 | 5 | 8 | 1 | **76** |
| `reflect` | 12 | 26 | 18 | 4 | 1 | 26 | 0 | **75** |
| `storage` | 7 | 13 | 42 | 3 | 4 | 8 | 1 | **71** |
| `tunnel` | 6 | 17 | 22 | 2 | 1 | 17 | 3 | **62** |
| `platform` | 13 | 46 | 1 | 2 | 0 | 1 | 1 | **51** |
| `config` | 8 | 15 | 23 | 2 | 4 | 4 | 2 | **50** |
| `logging` | 3 | 15 | 25 | 2 | 4 | 4 | 0 | **50** |
| `rpc` | 8 | 17 | 22 | 2 | 0 | 6 | 0 | **47** |
| `path` | 2 | 30 | 2 | 1 | 2 | 3 | 1 | **39** |
| `bufio` | 9 | 15 | 9 | 1 | 2 | 9 | 0 | **36** |
| `hash` | 8 | 16 | 10 | 0 | 0 | 10 | 0 | **36** |
| `encoding` | 7 | 16 | 11 | 0 | 2 | 5 | 1 | **35** |
| `cache` | 10 | 2 | 15 | 2 | 0 | 4 | 0 | **23** |
| `metrics` | 3 | 8 | 13 | 1 | 0 | 1 | 0 | **23** |
| `container` | 14 | 6 | 12 | 0 | 3 | 1 | 0 | **22** |
| `sync` | 1 | 8 | 9 | 0 | 2 | 0 | 0 | **19** |
| `compress` | 7 | 9 | 3 | 0 | 1 | 5 | 0 | **18** |
| `relay` | 4 | 4 | 11 | 0 | 1 | 0 | 0 | **16** |
| `frame` | 2 | 4 | 3 | 1 | 0 | 6 | 1 | **15** |
| `resilience` | 5 | 1 | 7 | 2 | 2 | 0 | 0 | **12** |
| `net` | 3 | 0 | 9 | 2 | 0 | 0 | 0 | **11** |
| `slices` | 1 | 9 | 0 | 0 | 0 | 0 | 0 | **9** |
| `maps` | 1 | 6 | 0 | 0 | 0 | 0 | 0 | **6** |
| **合计** | **433** | **1572** | **1183** | **244** | **214** | **753** | **41** | **4007** |

## 5. 冻结子集：Go2Cpp-modules/base 的 7 个复用模块

| 包 | 对应模块 | 头文件 | 公开符号 | 模块内计数（函数/类/枚举/别名/常量/变量） |
|---|---|---:|---:|---|
| `base/encoding` | `encoding` | 7 | 35 | 16/11/0/2/5/1 |
| `base/error` | `error` | 9 | 121 | 63/29/5/5/18/1 |
| `base/hash` | `hash` | 8 | 36 | 16/10/0/0/10/0 |
| `base/log` | `logging` | 3 | 50 | 15/25/2/4/4/0 |
| `base/math` | `math` | 2 | 91 | 56/5/0/2/28/0 |
| `base/path` | `path` | 2 | 39 | 30/2/1/2/3/1 |
| `base/platform` | `platform` | 13 | 51 | 46/1/2/0/1/1 |
| **合计** | | **44** | **423** | 242/83/10/15/69/4 |

## 6. 冻结后流程

1. **新 API 走 PR**：PR 描述必须含「新增符号清单（签名）、动机、兼容性影响、测试覆盖」，
   并附 `docs/API-CHANGELOG.md` 条目；不改变已有符号的 PR 免冻结审查。
2. **变更记录**：合并前更新 `docs/API-CHANGELOG.md`（模板见该文件），条目含类型/模块/符号/
   兼容性/迁移/验证六项。
3. **语义版本**：当前 `v0.1.0`（`CMakeLists.txt:3` `project(go2cpp_runtime VERSION 0.1.0)`）
   → 本次冻结为 **`v1.0.0`**。之后：只增 = minor（v1.x.0）；无表面变化 = patch（v1.x.y）；
   删除/改名/语义变更 = major（v2.0.0，必须附迁移说明）。
4. **CI 防回退**：用 §7 脚本产出 `api-surface.json` 快照作为基线（建议入库
   `docs/reports/t3/api-surface-v1.0.0.json`）；出现符号删除/改名/签名变化即 fail。
5. **豁免**：内部头（规则 ③）与 `.h` 转发头不参与版本约束。

## 7. 复现命令

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/api_surface_scan.py --root . --json /tmp/api_surface.json
# 期望（2026-11-26 修正后）：hpp_total=445 hpp_scanned=433 hpp_skipped_internal=12
#       raw_decls=4269 qualified_skipped=163 symbols_dedup=4007

# AST 独立对拍（7 个自包含头；需 clang++ ≥ 18；辅助脚本未入库）
python3 /UserData/CodexWorkSpace/Go2Cpp-modules/tools/compare_ast_vs_scan.py
```

扫描器已入库 `scripts/api_surface_scan.py`（600 行，Python 3.12 标准库，
`sha256=6d08d1f684b913a4…bec52a5`，提交 `dd41a7e`）；同一输入重复运行两次，JSON `sha256`
均为 `75ef549c…`（确定性输出）。

## 8. 已知缺口与风险（不阻塞冻结）

- 6 个 `.h` 转发头与 `network/hook.hpp` 的 3 个 `extern "C"` C ABI 函数不在 `namespace go2cpp`
  口径内，未计入 4007；若未来承诺 C ABI，需单列冻结清单。
- `json/kstd/k_inline_{stack,vector}.hpp` 与 `tools/` 同名类（`go2cpp::KInlineStack`/`KInlineVector`）
  两份定义、分属两个模块计数；冻结不改，建议后续合并（ODR 风险）。
- AST 对拍仅覆盖 7 个自包含头（其余头依赖 asio/平台宏，编译成本高）；聚合头因 AST 会展开
  `#include` 而无法与「按文件归属」口径直接对比。
- `bento`（692，17.4%）是独立网络栈命名空间，本次按任务口径全量冻结；若要标 experimental，
  应在 v1.0.0 后新增而非本次改口径。

## 9. 2026-11-26 复核（HEAD `1d4e35f`，`feat/isolated`）

**结论：候选基线未保持 —— 公开符号净增 33（3978 → 4011），另有 16 个旧符号名被删除/改名。**

- 复跑：`python3 scripts/api_surface_scan.py --root /UserData/CodexWorkSpace/Go2cpp --json /tmp/api_scan.json`
- 计数：`hpp_total=445`（基线 433）、`hpp_scanned=433`（421）、`hpp_skipped_internal=12`（12）、
  `raw_decls=4274`（4236）、`qualified_skipped=163`（163）、`symbols_dedup=4011`（3978，**+33**）。
- 分项：函数 1575（+8）/ 类 1183（+16）/ 常量 753（+3）/ 枚举 245（+1）/ 别名 214（+5）/ 变量 41（±0）。
- 与基线提交 `0ecc57e` 的 include 子树逐一 diff（忽略行号与所在文件，签名相同即视为同一符号）：
  - **真实新增 49、真实删除 16、仅换文件 26**（26 个迁移不改变总数，净额 49−16=+33）。
  - 新增归属：`container` KInline 系列 16（新增 9 个头，`9cbb8d6`/`a9a223a`，11-24 21:46–21:57）；
    `concurrency` 30（`Channel→ContextChannel` 改名后的新名 + `ChannelBase`/`FiberChannel` 等，
    11-24 19:57–21:30）；`debug::RegisterChannel` 签名随改名变化 1；**本日（11-26）新增仅 2**：
    `sse::kNoTimeout`、`net::kNoTimeout`（`0a88070`，11-26 14:26，均为显式无限超时常量）。
  - 删除归属：`concurrency` 15 个旧名（`ChannelStatus*`/`ChannelSendResult` 等，`docs/API-CHANGELOG.md:37-46`
    已记为 BREAKING 改名并给出迁移）；`debug::RegisterChannel` 旧签名 1。
- **本日改动判定**：`3891bde` 在 `k_inline_unordered_{map,set}.hpp` 新增的
  `go2cpp::container::kinline_test_hook::OnAllocationBeforeAlloc`（位于
  `#if GO2CPP_KINLINE_TEST_ALLOC_INJECTION` 内，生产构建钩子为空）被扫描器计入 1 个函数——
  扫描器只删除 `#` 行、不求解宏条件，属**误计**，不应计入公开面；`9558449` 的 http3
  `verify_peer` 仅默认值 `false→true`（无符号变化，但按 §2 规则 1「默认值生效结果不得改变」
  属语义变更，需变更记录）；`relay/lease.hpp` 仅注释；tunnel Host 校验与 Rehash 修复只动
  `src/` 或类内实现，无公开符号变化。
- **风险/建议**：`sse::kNoTimeout`、`net::kNoTimeout` 与 KInline 16 个符号在
  `docs/API-CHANGELOG.md` 未检索到条目；`kinline_detail`/`kinline_test_hook` 未被扫描器
  `INTERNAL_NS` 排除，建议先给扫描器加宏求值或命名空间后缀过滤，再把 4011 快照用于 CI 防回退。

## 9.1 2026-11-26 修正（扫描器口径 + 新基线，HEAD `c025f6d`）

- **扫描器修正**：`scripts/api_surface_scan.py` 的 `INTERNAL_NS` 增加 `kinline_detail` 与
  `kinline_test_hook`。两者都在公开头里，但前者是 `KInlineString` 的 sds 头实现细节
  （`KInlineSdsType`/`KInlineSdsHeaderSize`/`KInlineChooseSdsType`，仅内部调用），后者是
  仅在 `GO2CPP_KINLINE_TEST_ALLOC_INJECTION` 下声明的测试钩子（生产构建为空）。
- **宏处理**：扫描器**仍不求解宏条件**（只删 `#` 行）；测试钩子改为按命名空间排除，
  故宏求值成本问题不阻塞本基线。若未来其他宏块新增公开声明，需补宏求值或白名单。
- **新基线（实测）**：`hpp_total=445`、`hpp_scanned=433`、`hpp_skipped_internal=12`、
  `raw_decls=4269`、`qualified_skipped=163`、`symbols_dedup=4007`。
  - 4007 = 4011（§9 未修正值）− 4：`kinline_test_hook::OnAllocationBeforeAlloc` 1 个 +
    `kinline_detail` 的枚举 1 个、函数 2 个；`raw_decls` 同步 4274 → 4269（−5 条声明，
    钩子在 map/set 两个头各声明一次）。
  - 分类：函数 1572 / 类与结构体 1183 / 常量 753 / 枚举 244 / 别名 214 / 变量 41。
  - 与旧基线 3978 的差额 +29 为净值：§9 记录新增 49、删除/改名 16（+33），再减去本次排除的
    4 个 KInline 内部符号；归属见 §9（KInline 公开 12、concurrency 改名新增 30、
    `sse::kNoTimeout`/`net::kNoTimeout` 2 等）。
- **性质**：这是 **v0.9.0-rc1 候选基线**的更新（3978 → 4007，含 §9 已记录的 +33 净增），
  **不是 v1.0.0 正式冻结**；v1.0.0 仍以用户验收后另行声明为准（§2、§6）。CI 防回退可直接用
  4007 作为阈值，但需注意：`kinline_detail` 等内部命名空间若再次出现在公开头中，扫描器仍会排除。
- **验证**：`python3 scripts/api_surface_scan.py --root /UserData/CodexWorkSpace/Go2cpp --json /tmp/api_scan2.json`
  → `symbols_dedup=4007`（本文件表格与 §4 已按该实测值更新）。
