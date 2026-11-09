# Q05 · `/proc/self/maps` 匿名映射用途 + build-id

> **状态**：已决策（见 `WindowsCantDo/`）｜ **关联**：`platform_diff/09-diagnostics.md` §2、`13-equivalence-matrix.md` #49、`platform_diff_code/by-module/concurrency.md:1564`、`tooling.md:850`
> **一句话**：`/proc/self/maps` 每行自带「谁映射的」（pathname + inode）；Windows 的 `VirtualQuery` 只给 `MEM_PRIVATE`/`MEM_IMAGE`/`MEM_MAPPED`——**匿名区一律不知用途**，且 PE **没有 build-id**。

## 1. Linux 语义（精确定义）

- **格式**：`start-end perms offset dev inode pathname`，按地址升序、无空洞（空洞 = 未映射）。
- **可写成测试的边界**：
  1. `pathname` 为空 = **匿名映射**（堆、`mmap(MAP_ANONYMOUS)`、fiber 栈预留）；有路径 = 文件映射（`.so`、可执行体、`memfd`、`/dev/zero`）；
  2. `perms` 是 `rwxp` 四字符；`PROT_NONE` 的预留区也出现在表里（`---p`）——**这点很关键**：只看 `r--`/`rw-` 会漏掉 arena 的预留；
  3. `inode` 为 0 表示匿名/特殊；`[heap]`/`[stack]`/`[vdso]` 是内核加的别名；
  4. ELF 的 **build-id** 不在 maps 里，要从模块文件（或内存镜像）的 `PT_NOTE` 段读 `NT_GNU_BUILD_ID`。
- **本项目的两处用法**：① `src/concurrency/fiber.cpp:3308-3328` 指针审计（判断指针是否落在已知映射内，防野指针/arena 误判）；② `src/debug/diagnostic_agent.cpp:343-348` 采集模块基址 + build-id 做崩溃栈符号化。

## 2. Windows 为什么没有（API 层证据）

- `VirtualQuery` / `VirtualQueryEx`（Windows 2000+）返回 `MEMORY_BASIC_INFORMATION`：`BaseAddress`/`AllocationBase`/`AllocationProtect`/`RegionSize`/`State`/`Protect`/`Type`。`Type` 只有三种：`MEM_IMAGE`/`MEM_MAPPED`/`MEM_PRIVATE`。
  - **`MEM_PRIVATE` 不区分「堆」「fiber 栈」「线程栈」「JIT 代码」**，也没有 pathname / inode / 偏移语义——「用途」这一维在 API 层根本不存在。
- 模块侧有替代：`EnumProcessModulesEx`（Vista+；XP 用 `EnumProcessModules`，Windows 2000+）+ `GetModuleFileNameExW`（Windows 2000+，psapi）/ `GetModuleInformation`（Windows 2000+）。但**只覆盖 `MEM_IMAGE`**，匿名区拿不到归属。
- 文件映射区可反查文件名：`GetMappedFileNameW`（Windows XP+，psapi，需 `PROCESS_VM_READ`）——这是「部分有解」的关键 API。
- **PE 没有 build-id**：ELF 的 `NT_GNU_BUILD_ID` 在 PE 里没有对应物，链接器不生成。PE 里能当标识的只有：
  - `TimeDateStamp` + `SizeOfImage` + `CheckSum`（弱标识，重链接即变）；
  - CodeView 调试目录（`IMAGE_DIRECTORY_ENTRY_DEBUG` 里的 `RSDS` 记录）中的 **PDB GUID + Age**——唯一、稳定，但**前提是发布 PDB**。

## 3. 查过的工业实现（4 个，源码均在本机 `/tmp/refsrc/`）

| 项目 | 版本 | 它怎么做（文件:函数） | 为什么不能用于本项目 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/util.c:486 uv_resident_set_memory`（`:492 GetProcessMemoryInfo`）、`:866 uv_getrusage`（`:892` 同 API） | 只有**总量**（RSS/峰值/页错误），拿不到「区间 → 用途」；它对内存只做计量，不做归因 |
| **Boost.Stacktrace** | 1.83 | `libs/stacktrace/include/boost/stacktrace/detail/frame_msvc.ipp:106 DebugCreate(__uuidof(IDebugClient), ...)`、`:185/:195 idebug_->GetNameByOffset(...)`——Windows 侧走 **DbgEng COM + 符号路径（PDB）** | 它证明 Windows 的符号化靠 **PDB + 调试引擎**，不靠 build-id；且 DbgEng 自己也要先知道模块基址（`GetModuleByOffset` 一类），代价是拖入 `dbgeng.dll` |
| **SQLite** | 3.8.2 | `src/os_win.c:681 GetSystemInfo`（`dwPageSize`/`dwAllocationGranularity`，经 `aSyscall` 动态解析 `:686 osGetSystemInfo`）；`:3794` 附近只用粒度做映射对齐 | Windows 只暴露页/分配粒度，**没有「区间语义」**；SQLite 也不需要知道「这块是谁的」 |
| **CPython** | 3.8.2 | `Modules/mmapmodule.c:509/:1447 MapViewOfFile`（只**创建**映射，不枚举既有映射）；`Modules/faulthandler.c:1152` 的栈溢出测试只在 `HAVE_SIGALTSTACK` 下编译 | CPython 没有任何「读自己的映射表」的封装；Windows 崩溃时它只打印裸地址 |

## 4. 尝试过的替代方案（以及为什么不够）

| 方案 | 能做到什么 | 缺什么 | 结论 |
|---|---|---|---|
| `VirtualQueryEx` 遍历 | 全部区间 + `State`/`Type`/`Protect` | 匿名区不知用途；且必须收 `State != MEM_FREE`（只收 `MEM_COMMIT` 会漏 `MEM_RESERVE` 的 arena 预留——`concurrency.md:1564` 已记为 P1） | 能覆盖 ① 的指针审计，改判定即可 |
| `EnumProcessModulesEx` + `GetMappedFileNameW` | 模块基址/文件名；文件映射区能反查路径 | `MEM_PRIVATE` 仍无解；需 `PROCESS_VM_READ` | 覆盖 ② 的模块基址，是「有解」的一半 |
| **PDB GUID + Age** 代替 build-id | 唯一、可对接符号服务器 | 需要**发布 PDB**；`/DEBUG` 构建才有 | 可行，但有发布流程前提 |
| 哈希 PE 文件（SHA-256 截断） | 无需 PDB，与构建一一对应 | 崩溃现场要能读到磁盘上的 PE（可能已被替换/升级） | build-id 的退路 |

## 5. 产品影响

- `fiber.cpp:3308` 已有 Windows 兜底（`VirtualQuery` 枚举提交区），但按 `concurrency.md:1564` 的判定，**只收 `MEM_COMMIT` 会把 arena 的 `PROT_NONE` 预留判成野指针**——这是可修的 bug，不是能力缺失。
- `diagnostic_agent.cpp:343` 的 build-id 在 Windows 上**拿不到**：崩溃栈只能给「模块名 + RVA」，要符号化必须配 PDB；不带 PDB 发布 = 等于没有符号（`09-diagnostics.md:244` 已判「build-id 无等价」）。
- **用户可见**：Windows 版崩溃报告的可读性完全取决于是否随包发布 PDB；`/debug/resources` 的内存视图只能给「已提交/已保留/镜像」三类，给不出「这块是谁的」。

## 6. 需要决策的点（给选项，不要只问「怎么办」）

| 选项 | 代价 | 影响面 |
|---|---|---|
| **① 只列模块（`EnumProcessModulesEx`）+ 匿名区标 `MEM_PRIVATE`** | 实现简单（Vista+ 以内全是公开 API） | 指针审计要放宽（`MEM_PRIVATE` 一律当「可能有效」）；build-id 缺失 |
| **② 发布 PDB + 用 CodeView GUID/Age 代替 build-id** | 发布流程要带 PDB；包体变大；PDB 含符号信息 | 崩溃栈可符号化，GUID 能精确匹配二进制；可与符号服务器对接 |
| **③ 声明不支持**（`supports_build_id()==false`，内存视图只给汇总） | 无新流程 | 崩溃报告只有地址；诊断能力明显弱于 Linux |

## 7. 推荐

**选 ①+②，③ 只在「没带 PDB」的发布形态下降级。**

理由：这一步**查证后发现有解，判定要改**——模块基址与文件映射的名字可以用 `EnumProcessModulesEx`（Vista+）/`GetMappedFileNameW`（XP+）拿到，真正无解的只有 `MEM_PRIVATE` 的**用途**。所以 `13-equivalence-matrix.md` #49 **保持「近似等价（须论证）」**，只把降级边界写进括注：「模块/文件映射可解，匿名区用途不可解」——判定不升档（**三档之外没有第四档**）。

- ① 立刻可落地：`VirtualQueryEx` 过滤条件改 `State != MEM_FREE`（顺带关掉 `concurrency.md:1564` 的 P1）；
- ② build-id 用 **PDB GUID+Age** 作替代键：`diagnostic_agent` 的 `build_id` 字段在 Windows 上填 GUID（而不是留空/编一个），发布流程加一条「必须带 PDB」；
- ③ 仅当发布物没 PDB 时，`build_id` 返回 `nullopt` 并显式标注，**不允许填 0 或空串冒充**。

**用户最终决策（2026-11-10）**：**近似等价（须论证）：模块基址与文件映射名可解，`MEM_PRIVATE` 匿名区用途 + PE build-id 不可解**。
- **可解部分**（按 ①）：`EnumProcessModulesEx`（Vista+）+ `GetMappedFileNameW`（XP+）覆盖模块与文件映射；`VirtualQueryEx` 过滤条件改 `State != MEM_FREE`（顺带关掉 `concurrency.md` §1.8.10 的 P1）；
- **不可解部分**：`MEM_PRIVATE` 的**用途**（堆/fiber 栈/JIT 无法区分）显式报 `kPlatformUnsupported` + log；ELF build-id 在 PE 上不存在，替代键为 **PDB GUID + Age**（按 ②），无 PDB 时返回 `nullopt` 并显式标注。
无解子项作为**能力缺口**记入 [`WindowsCantDo/09-proc-maps.md`](../platform_diff/WindowsCantDo/09-proc-maps.md)。
