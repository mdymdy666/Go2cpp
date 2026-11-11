# 09 · `/proc/self/maps`：`MEM_PRIVATE` 匿名区用途 + PE 无 build-id

> **索引**：[README](README.md) §4 ｜ **对应问题**：[Q05](../../platform_diff_P0_questions/Q05-proc-maps.md)
> **本项只记「无解的那一半」**：模块基址与文件映射名（`EnumProcessModulesEx` + `GetMappedFileNameW`）
> **有解**，按「近似等价 + 补偿」留在模块文档（`concurrency.md` §1.8.10、`debug.md` §2.3），不进本目录。

## 1. 能力是什么（Linux 语义，精确到可写测试）

- `/proc/self/maps` 每行 `start-end perms offset dev inode pathname`，按地址升序、无空洞。
- 可写成测试的边界：
  1. `pathname` 为空 = **匿名映射**（堆、`mmap(MAP_ANONYMOUS)`、fiber 栈预留）；有路径 = 文件映射；
  2. `perms` 是 `rwxp`；`PROT_NONE` 的预留区也出现在表里（`---p`）——只看可读/可写会漏掉 arena 预留；
  3. `inode` 为 0 表示匿名/特殊；`[heap]`/`[stack]`/`[vdso]` 是内核加的**用途别名**；
  4. ELF 的 **build-id** 不在 maps 里，要从模块的 `PT_NOTE` 读 `NT_GNU_BUILD_ID`。

## 2. 为什么 Windows 没有（API 层证据）

- `VirtualQuery` / `VirtualQueryEx`（2000+）返回 `MEMORY_BASIC_INFORMATION`，`Type` 只有三种：
  `MEM_IMAGE` / `MEM_MAPPED` / `MEM_PRIVATE`。**`MEM_PRIVATE` 不区分「堆 / fiber 栈 / 线程栈 / JIT 代码」**，
  也没有 pathname / inode / 偏移语义——「用途」这一维在 API 层根本不存在。
- 模块与文件映射有替代：`EnumProcessModulesEx`（Vista+）+ `GetModuleFileNameExW`（2000+）、
  `GetMappedFileNameW`（XP+，需 `PROCESS_VM_READ`）；但这些**只覆盖 `MEM_IMAGE`/`MEM_MAPPED`**。
- **PE 没有 build-id**：ELF 的 `NT_GNU_BUILD_ID` 在 PE 里没有对应物，链接器不生成。
  PE 能当标识的只有 `TimeDateStamp + SizeOfImage + CheckSum`（弱标识，重链接即变）或
  CodeView 调试目录里的 **PDB GUID + Age**（唯一、稳定，但**前提是发布 PDB**）。

## 3. 工业库怎么做（≥2 个，带版本 + `文件:函数`）

| 项目 | 版本 | 它怎么做（文件:函数） | 为什么不能用于本项目 |
|---|---|---|---|
| **libuv** | 1.53.0 | `src/win/util.c:486 uv_resident_set_memory`（`:492 GetProcessMemoryInfo`）、`:866 uv_getrusage` | 只有总量（RSS/峰值/页错误），拿不到「区间 → 用途」；它对内存只计量、不归因 |
| **Boost.Stacktrace** | 1.83 | `libs/stacktrace/include/boost/stacktrace/detail/frame_msvc.ipp:106 DebugCreate`、`:185/:195 idebug_->GetNameByOffset(...)`：Windows 侧走 **DbgEng COM + PDB** | 它证明 Windows 符号化靠 PDB + 调试引擎，不靠 build-id；且拖入 `dbgeng.dll` |
| **SQLite** | 3.8.2 | `src/os_win.c:681 GetSystemInfo`（页/分配粒度，经 `aSyscall` 动态解析）、`:3794` 附近只用粒度做映射对齐 | Windows 只暴露页/分配粒度，**没有「区间语义」** |
| **CPython** | 3.8.2 | `Modules/mmapmodule.c:509/:1447 MapViewOfFile`（只创建映射，不枚举既有映射）；`Modules/faulthandler.c:1152` 栈溢出测试只在 `HAVE_SIGALTSTACK` 下编译 | 没有任何「读自己的映射表」封装；Windows 崩溃时只打印裸地址 |

## 4. 本项目的处理（用户决策的落地口径）

- **可解部分**：`VirtualQueryEx` 遍历（过滤 `State != MEM_FREE`，顺带修 `concurrency.md` §1.8.10 的 P1——
  `MEM_RESERVE` 的 arena 预留不能判成野指针）+ `EnumProcessModulesEx`/`GetMappedFileNameW` 取模块与文件映射名；
  判定「近似等价」，补偿写进 API 文档。
- **不可解部分**：`MEM_PRIVATE` 的**用途**显式报 `kPlatformUnsupported` + log；
  ELF build-id 改用 **PDB GUID + Age** 作替代键，无 PDB 时返回 `nullopt` 并显式标注，
  **不允许填 0 或空串冒充**。

## 5. 上层怎么感知

- 匿名区用途：`kPlatformUnsupported`（`PlatformAbilityError`），能力名建议 `proc_maps_private`。
- 内存视图：只给「已提交/已保留/镜像」三类 + 模块名；`build_id` 字段在 Windows 上是 PDB GUID（无 PDB 为 `nullopt`）。

## 6. 对用户的影响

崩溃报告的可读性完全取决于是否随包发布 PDB；`/debug/resources` 的内存视图给不出「这块是谁的」，
只能给区间类型与归属模块。

## 7. 验证方式（怎么测「确实不支持」而不是「实现错了」）

1. 断言 `DescribePrivateRegion(addr)` 返回 `kPlatformUnsupported`，且 log 前缀正确（**该函数尚未落地**，全树 0 命中；本条是待补接口的验收口径）；
2. 断言 `VirtualQueryEx(MEM_RESERVE)` 的 arena 地址**不再**被判野指针（`concurrency.md` §1.8.10 的 P1 用例）；
3. build-id：带 PDB 的构建返回 32 位 GUID + Age，与 `dumpbin /headers` 的 `RSDS` 记录逐字段一致；
   不带 PDB 的构建返回 `nullopt`（断言**不是**空串/全 0）。
