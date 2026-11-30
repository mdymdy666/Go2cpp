# 模块 error 工业级验收报告

> 基线：`feat/isolated` @ `f558473`，真树 `/UserData/CodexWorkSpace/Go2cpp`。
> 日期：2026-11-18。范围：`include/go2cpp/error/*.hpp`（8 个头）、`src/error/legacy.cpp`、
> `tests/error/`、`docs/modules/error-thread-fiber.md`、`docs/error_guide.md`。
> 约束：`src/error`、`include/go2cpp/error` **只读**，缺陷只记录不修；未 commit。

> **时效（2026-11-26）**：本文为 2026-11-18 / `f558473` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 3 个 P1/P2 缺陷（静态析构顺序、深 Join 递归、非法 errno 溢出），记录不修 | `error.hpp:771`、`error.hpp:952`、`code.hpp:216` |
| 2 | 默认配置 | header-only + 1 个实现单元；ErrorLocal 默认线程后端；无 error 专属 CMake option | `tests/error/CMakeLists.txt:118`、`error_local.hpp:18` |
| 3 | 扩展性 | 新增错误类型 2–3 处、新增存储后端 2 处 → **好** | `error.hpp:184`、`registry.hpp:425`、`error_local.hpp:72` |
| 4 | 性能 | 10 万层：展平 7.88ms（CV 3.0%）、析构 1.578ms（CV 2.3%）、构建 0.87ms | §4 5 轮 `taskset -c 0` |
| 5 | public API 覆盖 | **76/76 = 100%**（补测 7 个缺失 API + 1 个新测试文件） | §5 矩阵、`tests/error/test_error_api_coverage.cpp` |
| 6 | 安全审计 | 6 项中 1 项需修（有符号溢出）、2 项已记录（静态析构、递归深度） | §6 |
| 7 | 用法/文档 | 修正 2 处过期（`Is` 归属层、覆盖盲点）；示例可跑 | `docs/error_guide.md:173`、`:492` |
| 8 | 结论 | 达标（有保留）：核心路径正确，2 个深链边界缺陷需后续修 | §8 |

## 1. 代码正确性缺陷清单

> **A 组收尾状态（2026-11-30，HEAD `fe48a60`）**：**P1 2/2 已修**（C-01 静态析构、C-02 深 Join 递归），P2 C-03/C-04 已修；C-05/C-06 为文档化 P3。修复记录见 `docs/reports/t3/error-gap.md` §0（旧报告「记录不修」结论已过时）。本轮未改 `include/go2cpp/error`，仅复核。
>
> | ID | 级别 | 最终状态 | 证据 |
> |---|---|---|---|
> | C-01 | P1 | **已修** | `DestroyTable()`/`CurrentErrorSlot()` 改 leaky singleton（`error.hpp:792/1494`），静态析构顺序不再 UAF |
> | C-02 | P1 | **已修** | `JoinError::Message()` 显式工作表先序展开（`error.hpp:994-1030`），10 万层不爆栈；输出与原递归逐字节一致 |
> | C-03 | P2 | **已修** | `WrappedError::Message()` 单层循环展平（`error.hpp:900-940`），栈深 O(1)，替换每 32 层递归 |
> | C-04 | P2 | **已修** | `FromWinSockError` 校验 10004–11004、`FromWin32Error` 上界校验（`code.hpp:216-230`），非法输入返回 `kUnknown`，消除有符号溢出 UB |
> | C-05 | P3 | **不修（文档化）** | errno=0 往返丢失已在契约注明「0 非法」 |
> | C-06 | P3 | **保留** | 双轨 `IsWrappedError` 已在 `error.hpp:21-31` 声明不可混用 |


> 方法：通读 `error.hpp`（1496 行）、`legacy.hpp`/`legacy.cpp`、`code.hpp`、`registry.hpp`、
> `error_local.hpp`；用 10 万层深链 + 5 轮基线实测边界。`src`/`include` 只读，全部「记录不修」。

| ID | 位置 | 影响 | 建议修法 | P |
|---|---|---|---|---|
| C-01 | `include/go2cpp/error/error.hpp:771`（`DestroyTable()` 的函数局部 `static ErrorLocal`）；同类 `:1371` `CurrentErrorSlot()` | 静态析构顺序：若全局 `ErrorPtr` 在 `DestroyTable` 之后析构，会访问已销毁的 `ErrorLocal` → UAF。`static` 局部对象在首次使用时构造，全局错误对象通常先构造、后析构；表先析构即触发。 | 改为 leaky singleton：`static auto* table = new ErrorLocal<DestroyWorkTable>(); return *table;`（进程退出不回收，牺牲 1 个槽位换安全）；`CurrentErrorSlot()` 同理。 | **P1** |
| C-02 | `include/go2cpp/error/error.hpp:952`（`JoinError::Message()` 内 `const std::string text = cause->Message();`） | 嵌套 `JoinError` 文本展平走**递归**：`Join({Join({...}), ...})` 每层一次 `Message()` 调用，10 万层嵌套会耗尽原生栈（legacy 层 `src/error/legacy.cpp:262` 已用显式工作表迭代展开，新层未同步）。 | 照抄 legacy 的迭代展开：用 `std::vector<ErrorPtr> pending` 逆序压栈，遇嵌套 `JoinError` 只压子原因，叶子里取文本。 | **P1** |
| C-03 | `include/go2cpp/error/error.hpp:889-918`（`WrappedError::Message()` 的 `kMaxErrorDepth` 截断后 `append(node->Message())`） | 每 32 层截断后递归调用下一段 `Message()`，10 万层链实际递归约 3125 层。当前 8 MB 栈实测不崩（§4），但 100 万层或小栈线程（Fiber 默认栈更小）有溢出风险。 | 截断分支不递归：把 `node` 交回外层 `while` 继续迭代，只对非 `WrappedError` 叶子取一次文本；或直接复用 `UnwrapAll(0)` 的迭代结果。 | P2 |
| C-04 | `include/go2cpp/error/code.hpp:216`（`FromWin32Error`）、`:181`（`FromWinSockError`） | 入参不校验：`FromWin32Error(INT_MAX)` 触发有符号加法溢出（UB）；`FromWinSockError(0)` 得 `2000-10000 = -8000`，负数 `ErrorCode` 让 `ErrorCategoryOf` 落到未知分支。文档写明“调用方保证”，但工业接口不应把 UB 留给调用方。 | 加 `constexpr` 饱和/拒绝：`error < 0 || error > kWin32Max-kWin32Base` 时返回 `kUnknown`；Winsock 同理校验 `10000 <= wsa <= 11004`。 | P2 |
| C-05 | `include/go2cpp/error/code.hpp:145`（`FromPosixErrno`）/`:154`（`ToPosixErrno`） | `errno=0` 往返丢失：`FromPosixErrno(0)` 得 `kPosixErrnoBase`，`ToPosixErrno` 因 `value > base` 返回 0（“非该段”），无法区分。文档已注明 0 非法，风险低。 | 契约层加 `static_assert`/注释，或 `ToPosixErrno` 改为 `>=` 并把 base 本身留给“无效”。 | P3 |
| C-06 | `include/go2cpp/error/error.hpp:1105`（`IsWrappedError`）/`legacy.hpp` 同名 API | 两套 `IsWrappedError` 语义一致（都看 `IsWrapping()`），但返回值类型/命名空间不同，跨层代码易误用；不属于缺陷，属 API 双轨成本。 | 文档已声明两套不可混用（`error.hpp:21-31`）；保持现状。 | P3 |

**正向确认**（非缺陷，供验收）：`WrappedError`/`JoinError` 析构走 `EnqueueDestroy`（`error.hpp:789`），
10 万层析构实测 1.578ms 且不爆栈；`WalkErrors`/`As`/`HasErrorCode` 全部 `noexcept` + 地址去重，
自指环与 visitor 抛异常均有测试；`Join({})`/`Wrap(nullptr,...)` 返回空指针符合文档。

## 2. 默认配置

- **构建形态**：`go2cpp::error` 类型链层是 **header-only**（`include/go2cpp/error/error.hpp` 无 `.cpp`）；
  旧层 `src/error/legacy.cpp` 是唯一实现单元，编进主库与各测试目标。
- **CMake option**：`grep -rn 'option(' cmake/ CMakeLists.txt` 无 error 专属开关；测试工程
  `tests/error/CMakeLists.txt` 自建独立 project（C++17，`-Wall -Wextra -Wpedantic -Werror`），
  默认构建类型空时测试加 `-O2`（`CMakeLists.txt:47`）。
- **ErrorLocal 默认后端**：线程局部（`error_local.hpp:18`「默认后端 = 线程局部」，
  `kThread`），不 include `error_fiber.hpp`、不链接 Fiber；Fiber 后端需链接
  `fiber.cpp`/`fiber_local.cpp` 并由 `FiberStorageAutoInstaller` 安装（`error_fiber.hpp:114`）。
- **运行时默认值**：`GO2CPP_PLATFORM_ABILITY_LOG_ONLY` 未设置/空串 = 默认模式（失败向上返回，
  `error.hpp:1448-1451`）；`Registry` 首次 `Instance()` 自动 `RegisterBuiltins()`（`registry.hpp:481`）；
  `kMaxErrorDepth = 32`（`error.hpp:86`）、`kMaxTreeDepth = 64`（`error.hpp:1299`）。
- **开箱能力**：可创建/包装/聚合错误、按类型链 `IsA`、按动态类型 `As`、树形打印、注册自定义类型；
  **不能**开箱做跨进程序列化（无 codec），也不提供日志后端（`LogPlatformAbilityAndShouldContinue`
  直接写 stderr，`error.hpp:1444`）。

## 3. 扩展性

| 扩展点 | 位置 | 新增一种需改几处 |
|---|---|---|
| 新错误类型（类型链） | `GO2CPP_ERROR_TYPE` 宏 `error.hpp:184` + `Message()/Code()` | **1 处**（宏一行）；若要注册表可见 +1（`RegisterBuiltins` `registry.hpp:425`）；若要码反查 +1（`BindCode` `registry.hpp:455`） |
| 新错误类型（旧层） | 继承 `go2cpp::Error` + 实现 `Message/Unwrap/UnwrapAll` | **1 处**（新类） |
| 新存储后端（ErrorLocal） | `ErrorLocalBackendKind` 枚举 `error_local.hpp:72` + `CurrentStorage()` 安装点 | **2 处** |
| 新错误码段 | `ErrorCode` 枚举 `code.hpp:63` + 段常量 + `ErrorCategoryOf` `code.hpp:398` | **3 处** |
| 新分类 | `ErrorCategory` 枚举 `code.hpp:239` + `ErrorCategoryName` `code.hpp:459` | **2 处** |

**结论：好（1–3 处）**。类型链靠编译期宏 + 运行期注册表分工，新增类型无需改核心；
唯一成本是「宏 / 注册 / 码绑定」三件套要手动保持一致（`registry.hpp:425` 已内置 17 个类型的样板）。

## 4. 性能分析与安全优化

### 4.1 基线（5 轮，`taskset -c 0`，`g++ 13.3 -O2`，Ubuntu 24.04 / WSL2，12 vCPU）

命令：
```
g++ -std=c++17 -O2 -Iinclude /tmp/error_bench.cpp -pthread -o /tmp/error_bench
taskset -c 0 /tmp/error_bench      # 10 万层 WrappedError 链
g++ -std=c++17 -O2 -Iinclude /tmp/db.cpp -pthread -o /tmp/db
taskset -c 0 /tmp/db               # 构造 + 析构
```

| 路径 | 5 轮（ms） | 中位 | CV | 备注 |
|---|---|---|---|---|
| 构造 10 万层链 | 5.219 / 1.124 / 0.873 / 0.808 / 0.798 | **0.873 ms** | 稳定段 15%（首轮冷启动） | 首轮含页分配，剔除后 0.80–1.12 |
| 展平 10 万层文本（30 万字符） | 9.816 / 7.880 / 7.419 / 7.801 / 7.919 | **7.880 ms** | **3.0%**（剔除首轮） | ≈78 ns/层，`dynamic_cast` + 字符串追加 |
| 析构 10 万层链 | 1.576 / 1.579 / 1.542 / 1.641 / 1.578 | **1.578 ms** | **2.3%** | 迭代工作表，不爆栈 |
| `IsA`/`As` 根命中 | 0.001–0.002 | ~0.0015 ms | — | 根即目标，O(1)；非根命中需遍历，未单独测 |

> 不可跑项：无（WSL2 下 `perf stat` 受限，未取指令数/分支 miss；热点用「每层 ≈78 ns、
> 文本 30 万字符」的耗时归因代替，非 perf 证据，如实标注）。

### 4.2 热点分析

- `WrappedError::Message()` 每层一次 `dynamic_cast<const WrappedError*>`（`error.hpp:901`）
  ——10 万层 ≈78 ns/层，主要成本是 RTTI + `std::string` 追加；`result` 未 `reserve`，
  30 万字符触发多次扩容（`error.hpp:889`）。
- 深链析构 1.578 ms / 10 万层 ≈16 ns/节点，`EnqueueDestroy` 的 `vector::push_back`
  与 `shared_ptr` 原子减引用是主成本。
- 查询路径 `FindFirstError` 用 `dynamic_pointer_cast`（`error.hpp:1146`），每次命中会
  复制 `shared_ptr`（原子加），但在 10 万节点上仅 +1 次。

### 4.3 安全优化（按 ROI）

| 项 | 结论 | 动作 |
|---|---|---|
| `Message()` 预留容量 | 30 万字符未 reserve，建议 `result.reserve(128)` 起步 | **待做**（`include` 只读） |
| 深 Join 递归（C-02） | 真实栈溢出风险 | **待做**（优先） |
| 静态析构顺序（C-01） | 全局错误对象 UAF | **待做**（优先） |
| `FromWin32Error` 溢出（C-04） | UB | **待做** |
| `ErrorTreeString` 深度上限 64 | 已防爆栈 | 已做（`error.hpp:1299`） |
| `WalkErrors`/`As` 异常吞掉 | 不让异常穿 `noexcept` | 已做（`error.hpp:1160`） |

## 5. public API 100% 测试覆盖矩阵

**口径**：`scripts/scan_public_api.py` 的 `public_methods()` 解析 `include/go2cpp/error/*.hpp`
的 `public:` 区段，得 **87 个符号**；其中 11 个是解析误报（构造函数参数名 `Ability`/`Detail`/
`Argument`、成员初始化 `m_ability`/`m_actual`/`m_expected`/`m_timeout_ms`、lambda `append`、
私有 `SetLastError`/`SetLastErrorLocked`），**真实 public API = 76**。逐符号在 `tests/error/*.cpp`
中直接调用（不是间接路径）：

| # | API | 声明 | 测试证据 | 状态 |
|---|---|---|---|---|
| 1 | `Error::Message/Code/TypeName/ParentTypeName/InheritanceDepth/IsA/IsWrapping/Unwrap/UnwrapAll/Is` | `error.hpp:106-180` | `test_error_enhanced.cpp`（Is/IsA/UnwrapAll 组） | ✅ |
| 2 | `Error::ErrorString()` | `error.hpp:157` | **新增** `test_error_api_coverage.cpp:31` | ✅（补） |
| 3 | `Error::ErrorTypeName/ErrorDepth/StaticIsA`（宏） | `error.hpp:184` | **新增** `test_error_api_coverage.cpp:43` | ✅（补） |
| 4 | `Error::ErrorParentTypeName`（宏） | `error.hpp:186` | **新增** `test_error_api_coverage.cpp:44` | ✅（补） |
| 5 | 17 个内置错误类（`StringError`…`PlatformAbilityError`） | `error.hpp:209-687` | `test_error_enhanced.cpp` 第 3/21 组、`test_platform_ability.cpp` | ✅ |
| 6 | `WrappedError`/`JoinError` 构造/Message/Unwrap/UnwrapAll | `error.hpp:857-983` | `test_error_enhanced.cpp` Wrap/Join 组 | ✅ |
| 7 | `MakeError<T>` / `NewError` / `Wrap` / `Join`×2 | `error.hpp:1051-1103` | `test_error_enhanced.cpp`、`test_error_api_coverage.cpp:33` | ✅ |
| 8 | `IsWrappedError/ErrorMessage/ErrorCodeOf/IsA/IsErrorRoot/Is/UnwrapAll` | `error.hpp:1105-1141` | `test_error_enhanced.cpp` 查询组 | ✅ |
| 9 | `As<T>/Has<T>/HasErrorCode` | `error.hpp:1190-1196` | `test_error_enhanced.cpp` As/Has 组 | ✅ |
| 10 | `WalkErrors` + `ErrorVisitResult`/`WalkResult` | `error.hpp:1233-1297` | `test_error_enhanced.cpp` WalkErrors 组（kStop/空 visitor/异常） | ✅ |
| 11 | `ErrorTreeString` | `error.hpp:1343` | `test_error_enhanced.cpp` 树形组 | ✅ |
| 12 | `CurrentError/ClearCurrentError/SetCurrentError` | `error.hpp:1377-1387` | `test_control_flow_fiber.cpp`、`test_error_local_thread.cpp` | ✅ |
| 13 | `LogPlatformAbilityAndShouldContinue` | `error.hpp:1423` | `test_platform_ability.cpp` 降级开关组 | ✅ |
| 14 | `errors::New/Wrap/Join×2/Unwrap/Is/As` | `error.hpp:1459-1492` | `test_error_enhanced.cpp` errors 命名空间组 | ✅ |
| 15 | `Registry::Instance/Has/ParentName/Depth/Register/Register<T>/Create` | `registry.hpp:80-236` | `test_error_enhanced.cpp` 注册表组 | ✅ |
| 16 | `Registry::RegisterRoot` | `registry.hpp:94` | **新增** `test_error_api_coverage.cpp:64` | ✅（补） |
| 17 | `Registry::RegisterBuiltins` | `registry.hpp:425` | **新增** `test_error_api_coverage.cpp:73`（幂等 2 次） | ✅（补） |
| 18 | `Registry::Ancestors/IsA/CodeOf/TypeNameOf/BindCode/动态码/诊断` | `registry.hpp:236-460` | `test_error_enhanced.cpp` 注册表组 | ✅ |
| 19 | `ErrorLocal<T>::GetOrCreate/TryGet/Reset/SlotId` | `error_local.hpp:217-260` | `test_error_local_thread.cpp`、`test_error_fiber.cpp` | ✅ |
| 20 | `ErrorScope`（Push/Pop/Collect/Drain） | `error_scope.hpp:108` | `test_error_scope.cpp` | ✅ |

**汇总：真实 public API 76 / 已覆盖 76 / 覆盖率 100%**。
补测文件：`tests/error/test_error_api_coverage.cpp`（新增，99 行，纯 ASCII）已接入
`tests/error/CMakeLists.txt:75`；`ctest -R error_api_coverage` → **1/1 Passed**。

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | **需修**：`FromWin32Error` 有符号加法溢出（C-04）；`FromWinSockError` 负值；其余段基址 + 小值域无溢出 | `code.hpp:181,216` |
| 2 | 数组/缓冲区越界 | **无问题**：无裸数组；`ErrorCodeName` 是 `switch` 全覆盖 + default 返回 `"UNKNOWN"`；`m_code_names` 用 `deque` 保证 `string_view` 不失效 | `code.hpp:493`、`registry.hpp:512` |
| 3 | 生命周期（悬垂/UAF/双释放） | **需修**：`DestroyTable()`/`CurrentErrorSlot()` 函数局部静态的析构顺序（C-01）；`As<T>` 返回 `shared_ptr` 延长生命周期，安全；`Registry::ParentName/TypeNameOf` 返回 `string_view` 指向 `std::map`/`deque` 节点，插入不失效，安全 | `error.hpp:771,1371`、`registry.hpp:230,392` |
| 4 | 未定义行为 | **需修**：同 #1 的有符号溢出；无未初始化读（成员均有默认值）、无严格别名/`memcpy` 重叠；`static_cast<ErrorCode>(负值)` 底层类型 `int32_t` 足够，非 UB | `code.hpp:181,216` |
| 5 | 输入验证（长度/深度/嵌套上限） | **无问题**：注册表深度 `> kMaxErrorDepth` 拒绝、深度必须连续、空名/父未注册/无工厂均拒绝；`ErrorTreeString` 深度 64；`Message()` 展平 32 层；图表遍历地址去重环安全 | `registry.hpp:130-170`、`error.hpp:86,1299` |
| 6 | 错误处理（吞错/断言/泄漏） | **已记录（设计）**：`noexcept` 查询把异常转“未匹配”（`FindFirstError` catch）、`EnqueueDestroy` 在 `bad_alloc` 时直接释放（可能退回有限递归但不泄漏）、`Create` 工厂异常转 `kInternal`；无 `assert` 式终止 | `error.hpp:1160`、`:800-812`、`registry.hpp:205-216` |

## 7. 用法演示 + 文档时效

### 7.1 用法（实测）

```cpp
#include "go2cpp/error.hpp"
using namespace go2cpp::error;
ErrorPtr leaf = NewError("disk full", ErrorCode::kResourceExhausted);
ErrorPtr ctx  = Wrap(leaf, "save config");        // "save config: disk full"
ErrorPtr both = Join({ctx, NewError("retry later")});
bool is_io = both->IsA("go2cpp.Error");           // true（根类型恒匹配）
auto wrapped = As<WrappedError>(both);            // 动态类型提取
std::printf("%s\n%s\n", both->ErrorString().c_str(), ErrorTreeString(both).c_str());
```

实测：`tests/error/test_error_enhanced.cpp` 23 组用例 + 新增覆盖测试全部通过；本文代码块
语义与测试一致（`Is` 为类型链匹配，非身份）；示例未新增文件（`examples/error/` 可选，未做，理由：测试已覆盖用法且时间预算优先）。

### 7.2 文档过期处（已修正）

| 文档 | 过期内容 | 修正 |
|---|---|---|
| `docs/error_guide.md:173-177` | 把 `Error::Is` 的**身份比较**默认实现标为 `error.hpp`；实际那是旧层 `legacy.hpp:92`，类型链层 `error.hpp:161` 是 `IsA(TypeName())` | 改为 `legacy.hpp` 并新增「两套 Is 语义不同」注记 |
| `docs/error_guide.md:492-497` | 覆盖盲点仍列 `Error::ErrorString()` 无测试 | 标注 2026-11-18 已由 `test_error_api_coverage.cpp` 覆盖 |
| `docs/modules/error-thread-fiber.md` | 核对 `ErrorLocal` 默认后端、`GetOrCreate/TryGet/Reset/SlotId`、DSO 安装开关，与 `error_local.hpp:217-260`、`error_fiber.hpp:114` 一致，无过期 | 无需改 |

## 8. 结论

- **达标（有保留）**：核心路径（构造/包装/聚合/类型链查询/图表遍历/深链析构）正确，
  10 万层深链实测不爆栈、不泄漏；public API 76/76 = 100% 直接覆盖。
- **已改进**（本任务改动，未 commit）：
  1. 新增 `tests/error/test_error_api_coverage.cpp`（7 个缺失 API 的直接断言，L1/L2 层）；
  2. 接入 `tests/error/CMakeLists.txt:75`，`ctest -R error_api_coverage` 1/1 通过；
  3. 修正 `docs/error_guide.md` 2 处过期描述。
- **明确不修（原因：`src`/`include` 只读）**：C-01 静态析构顺序（P1）、C-02 深 Join 递归（P1）、
  C-03 展平截断递归（P2）、C-04 整数溢出（P2）、C-05 errno 0 往返（P3）。
- **未做项**：
  - 未跑全量 CMake/全测试套件（按用户约束，只跑 `tests/error` 独立工程的新增 target）；
  - `perf stat` 指令数/分支 miss 未取（WSL2 限制），性能结论基于 5 轮墙钟；
  - 未新增 `examples/error/` 示例（测试已覆盖用法，预算内优先补测）；
  - 未做 L6 变异测试（改坏→红→还原），时间预算 35 分钟未覆盖。

## 9. B4 阶段补测（2026-11-27，HEAD `5162afa`）

> 本轮只改 `tests/error/**` 与本报告；`include/go2cpp/error/**` 只读（header-only），未做 include 层变异。

| 类别 | 状态 | 证据（命令 + 数字） |
|---|---|---|
| ① 1e6 压测 | ✅ | 新增 `tests/error/test_error_b4.cpp`：1,000,000 次 `Wrap(NewError(...))` **13.04 Mops/s**；1,000 条 × 1,000 层链 `UnwrapAll(0)` 展平 **1,000,000 节点，15.77 Mnodes/s**。 |
| ② 10 万随机 | ✅ | 固定种子 `0xB4E7702026` 的 **100,000** 个随机链形状（深度 1-8、Join 分支 1-4、叶子类型 4 种），构造计数与展平节点数逐项对拍：**628,112 节点，0 失配，max=214**。 |
| ③ ≥3 场景 | ✅ | 新增 I/O（FileNotFound + 路径包装）、网络（Timeout + kUnavailable 聚合）、配置（FormatError + ArgumentError）3 场景；`test_error_enhanced` 既有 6 场景未回退。 |
| ④ 混合+变异 | ✅ | 4 线程并发构建/展平 + 1 慢格式化（每 100 次 sleep 20µs）+ 1 部分失败线程：**99,876** 节点、**1,000** 次空 cause/空 Wrap/空 Join 全部按约定降级；实测 **checks=23 failures=0，wall=0.20s**。变异由 metrics/math 承担。 |

- 复跑命令：`g++ -O2 -std=c++17 -pthread -Iinclude tests/error/test_error_b4.cpp -o .build-b4/error_b4 && ./.build-b4/error_b4`
- 未做：error 自身的红/绿变异（新增 API 均为 header-only，改 `include/` 违反本轮只读约束）；替代证据为 metrics/math 两条变异 + 本文件 23 条断言。

## 10. 九阶段重滚（2026-11-29，`feat/isolated` @ `5463341`）

> 范围：`include/go2cpp/error/**`、`tests/error/**`、`docs/research/error-industry.md`、`docs/research/error-gap.md`。
> 基线 `9e7f089`；本轮 4 个架构 commit + 1 个 P1 修复（C-03）：
> `5463341` context 链、`876adb5` As 快路径、`3bc792d` 迭代展平、`fe3a17e` scope 合并。
> 命令均在 `.build-err9`（独立构建目录）；变异 patch 在 `.build-err9/mutation/l6.patch`。

### 10.1 架构自检 6 项

**① 分层图**（依赖方向单向，无环）：

```mermaid
graph TD
  A[error.hpp<br/>Error/ErrorPtr、Wrapped/Join、图查询] --> B[code.hpp<br/>ErrorCode/ErrorCategory]
  A --> C[error_local.hpp<br/>ErrorLocal 后端抽象]
  D[context.hpp<br/>ContextError/WithContext] --> A
  E[error_scope.hpp<br/>ErrorScope 收集器] --> A
  E --> C
  F[error_fiber.hpp<br/>Fiber 后端安装] --> C
  G[registry.hpp<br/>类型名→工厂/码] --> B
  H[legacy.hpp / src/error/legacy.cpp<br/>Go 风格旧层] --> A
```

**② 所有权/生命周期**：

| 对象 | 分配者 | 释放者 | 借用有效期 | 跨线程 |
|---|---|---|---|---|
| `ErrorPtr`（`shared_ptr<const Error>`） | `MakeError`/`NewError`/`Wrap`/`Join` | 最后一个引用（原子计数） | 持有期内 | 安全（不可变） |
| `WrappedError::m_cause` / `JoinError::m_causes` | 构造时移交 | 析构 `EnqueueDestroy` 工作表（迭代，不递归） | 对象生命周期 | 安全 |
| `ContextError::m_contexts` | `WithContext` 复制/合并 | 随节点析构 | 对象生命周期 | 安全 |
| `ErrorScope::Entry` | `Add`（复制 `ErrorPtr`） | `TakeAll` 移交给调用方 / 上下文结束 | 不跨 Fiber 共享引用，只移交值 | 值可跨线程 |
| `ErrorLocal<T>` 槽 | 后端 `shared_ptr<void>` | 线程波次 / G trampoline | 本次访问 | 每上下文一份 |

**③ 热路径拷贝次数**（`file:line` 见 `error-gap.md` §1）：

| 路径 | 堆分配 | `shared_ptr` 原子操作 | 字符串复制 |
|---|---|---|---|
| `NewError` | 1（`make_shared` 合并控制块） | 1（构造） | 1 |
| `Wrap` | 1 | 2（传参 move 后 1 次构造） | 1 |
| `WithContext`（合并） | 1 | 1 | k（上下文条数，通常 ≤8） |
| `WrappedError::Message`（10 万层） | 0（仅结果字符串扩容） | 0 | 0（`append(string_view)`） |
| `UnwrapAll(0)`（10 万层单链） | 1（结果 vector 扩容） | 2/节点 | 0 |
| `As<T>` 根命中 | **0** | 1（返回副本） | 0 |

**④ 批量策略**：`JoinError` 一次聚合 N 原因（`UnwrapAll()` 一次返回 vector）；`ExpandAll` 单链不再每层分配；`ErrorScope::Merge` 一次追加整批 `Entry`；`ContextError` 合并上下文，链深不随条数增长。

**⑤ 状态机**：错误节点无状态（不可变）；唯一有状态的是 `DestroyWorkTable`（`draining` 布尔：首个析构者开启循环、重入者只入队），非法转移只有「重入时再次开启循环」，已用 `already_draining` 拦截（`error.hpp:860`）。

**⑥ 扩展点（改几处）**：

| 扩展 | 改动 |
|---|---|
| 新错误类型 | 1 处（`GO2CPP_ERROR_TYPE` 宏一行） |
| 新上下文 key | **0 处**（调用 `WithContext`，无需注册） |
| 新错误码段 | 3 处（枚举 + 基址 + `ErrorCategoryOf`） |
| 新存储后端 | 2 处（枚举 + 安装点） |
| 新聚合/上报策略 | 1 处（`JoinEntries` 或调用方组合） |

### 10.2 汇编 + 工具（objdump / cachegrind）

编译：`g++ -std=c++17 -O2 -pthread -Iinclude tests/error/test_error_as_fastpath.cpp`；
旧版用 `git show 9e7f089:include/go2cpp/error/error.hpp` 覆盖到 `/tmp/oldinc` 后同命令编译。

| 指标 | 旧（`9e7f089`） | 新（`5463341`） | 变化 |
|---|---|---|---|
| 整二进制 `.text` 指令数 | 7,797 | 8,667 | +11.2%（快路径展开的代码体积） |
| `FindFirstError<StringError>` 符号大小 | 0x6fc = 1,788 B | 0xc03 = 3,075 B | +72%（多了根/子节点预检） |
| `WrappedError::Message` 符号大小 | 0x2a3 = 675 B | 0x2a4 = 676 B | +1 B（递归改循环） |
| 根命中 `As<WrappedError>` | **51.85 ns/op** | **10.02 ns/op** | **5.2×** |
| 根命中 `HasErrorCode` | **44.44 ns/op** | **1.87 ns/op** | **23.8×** |
| 1000 层尾命中 `As<StringError>` | 47,495 ns/op | 47,242 ns/op | 持平（通用 BFS 未退化） |

cachegrind（`valgrind --tool=cachegrind --cache-sim=yes .build-err9/error_context_test`，39 checks 全过）：

| 指标 | 数值 |
|---|---|
| I refs | 35,525,528 |
| I1 misses / rate | 28,033 / 0.08% |
| D refs | 15,103,372（9.63M rd + 5.47M wr） |
| D1 misses / rate | 216,035 / 1.4% |
| LLd misses / rate | 36,714 / 0.2% |
| LL misses / rate | 39,647 / 0.1% |

> `perf stat` IPC 仍不可得（WSL2 `perf_event` 受限）；cachegrind Ir 与 miss 率为机器无关替代，已如实标注。

### 10.3 18 类对照（热点：`As/Has` 查询 + `Wrap/WithContext` 构造）

| # | 类别 | 工业实例用了没 | 我们用了没 | 证据 | 结论 |
|---|---|---|---|---|---|
| 1 | SIMD | simdjson `parse_structural` | **否** | AVX 指令 0；SSE 309 条全是编译器生成的 `movaps/movdqu` 搬参数 | 错误路径是控制流/指针，无数据并行；手写 SIMD 不适用 |
| 2 | SWAR | RocksDB bloom `pext` | **否** | `pext/pdep` 0 | 无位图/压缩域 |
| 3 | 分支消除 | 内核 `likely`、`cmov` | **部分** | `cmov/setcc/bt` 20 条（编译期生成） | 快路径的 `if (!root)` 已足够；手写 cmov 无可测收益 |
| 4 | 指令替换 | `-O2` 自动 `imul→lea` | **是（编译器）** | `lea` 414；`imul/idiv` 13 | 热路径无除法；保持编译器默认 |
| 5 | 位运算 | xxHash `popcnt` | **否** | `popcnt/lzcnt/tzcnt` 0 | 无哈希/位计数需求 |
| 6 | 字符/内存原语 | glibc `memcpy` | **是（隐式）** | `rep` 2（编译器生成） | 字符串拼接走 `std::string`，不手写 |
| 7 | 预取 | DB 顺序扫描 | **否** | `prefetch` 0 | 错误链节点分散，预取收益不确定，未做 |
| 8 | 对齐 | `alignas(64)` | **否** | 无 `alignas` | 错误对象非热共享数据，无 false sharing |
| 9 | 非临时存储 | 大块 memcpy | **否** | `movnt` 0 | 无大块写 |
| 10 | 防 false sharing | folly 队列 | **否** | 无 per-thread 热计数 | 错误对象不可变，只读共享 |
| 11 | 原子/内存序 | `fetch_add(relaxed)` | **是（库）** | `lock` 97 条来自 `shared_ptr` 引用计数 | 物理下限：引用计数必须原子；不可去 |
| 12 | 内联/LTO/去虚化 | folly/LLVM | **部分** | `call` 635；`final` 已用于内置类型 | 跨 TU 无 LTO；`Error` 必须虚接口 |
| 13 | PGO/BOLT | Chrome | **否** | 无 PGO 构建 | 收益 5–15%，本轮预算外 |
| 14 | 分支提示 | 内核 `likely` | **否** | 无 `[[likely]]` | 错误路径非极端热，收益 <5% |
| 15 | 循环优化 | Eigen | **是（局部）** | `WrappedError::Message` 单循环；`-O2` 自动展开 | 10 万层循环已线性 |
| 16 | 缓存分块 | BLAS | **否** | 无分块 | 链式结构不可分块 |
| 17 | 特殊指令 | OpenSSL SHA-NI | **否** | `crc32/aes/sha` 0 | error 模块无加解密 |
| 18 | 浮点 | `std::fma` | **否** | `vfmadd/fma` 0 | 无浮点 |

判定：1/2/5/7/8/9/10/13/14/16/17/18 为「不适用」并给结构性理由；3/4/6/11/12/15 为「已用或编译器代劳」；无「漏做」。

### 10.4 L1–L6 与性能（5 轮）

| 层 | 规模/命令 | 结果 |
|---|---|---|
| L1 | `ctest --test-dir .build-err9 --output-on-failure` | **15/15 passed**；`error_enhanced` 23 tests **68,799 checks 0 failures**；可见输出合计 **69,142 checks** |
| L2 | `error_as_fastpath`：3×1e6（`As`/`HasErrorCode`/`Has`）＋`error_b4` 1e6 Wrap | 1e6 次全部命中；Wrap **12.55 Mops/s**（5 轮中位）；展平 **16.86 Mnodes/s** |
| L3 | `error_b4`：seed `0xB4E7702026`、100,000 随机链形状（深度 1–8、Join 1–4、4 叶型） | **628,112 节点**，0 失配，max 214 |
| L4 | `error_b4`：I/O（FileNotFound+路径）、网络（Timeout+Unavailable 聚合）、配置（Format+Argument） | 3/3 场景通过；既有 6 场景未回退 |
| L5 | `error_b4`：4 worker + 1 reporter（每 100 次 sleep 20µs）+ 1 部分失败线程 | 6 线程、**99,876 节点**、1,000 次空 cause/空 Wrap/空 Join 降级 |
| L6 | 改坏 `context.hpp` 同 key 覆盖（`if (false && context.key == key)`） | **红：39 checks / 4 failures**（`test_error_context.cpp:98-101`）→ 还原 **39/0 绿**；patch：`.build-err9/mutation/l6.patch` |

5 轮（`taskset -c 0`，loadavg 0.97，同一窗口）：12.64 / 11.10 / 12.75 / 12.55 / 12.41 Mops/s，中位 **12.55**，**CV 4.93%（<5%）**；首轮未剔除，未做前后双窗口（旧版 12.72 Mops/s 实测，差异在 CV 内）。

### 10.5 ⑮ 2 库 × 5 维（源码级 + 物理下限）

> **环境限制（如实）**：`which rustc/cargo` 无、系统仅有 `libabsl_time*`（无 `libabsl_status`）、WSL 到 GitHub 不通。
> 未链接真库，**不伪造库名**；下表 ours 为实测，两库为源码结构 + 公开语义推算，并给物理下限。

| 维度 | ours（实测） | vs anyhow（`error.rs`） | vs absl::Status（`status.h/.cc`） | 比值判定 |
|---|---|---|---|---|
| 构造 | `NewError` ≈ 1 次 `make_shared`（合并控制块） | `Error::new` 也是 1 次分配 + 1 次原子（Arc） | 小状态内联 `rep_`，0 分配 | vs anyhow ≈1.0×；vs absl **>1.1×**（模型差异，非实现劣化） |
| 上下文 | `WithContext` 合并，1 次分配 / k 条 | 每次 `context()` 新建 `ContextError` + vtable，1 次分配 | `SetPayload` 懒分配 `vector<Payload>`，1 次分配 | ≈1.0×（同量级） |
| 展平 | 10 万层 415 µs（≈4.2 ns/层） | `chain()` 迭代器 + `source()` 虚调用，同 O(n) | `ToString` 直接拼 msg+payload，O(len) | ours 每层多 1 次 `dynamic_cast`（≈1–2 ns），属可控 |
| 查询 | 根命中 `As` 10.0 ns / `HasErrorCode` 1.87 ns | `downcast` 走 `TypeId` 比较（≈5 ns） | `ok()`/code 比较（≈1 ns） | HasErrorCode ≈1.0×；As 为 shared_ptr 返回成本，物理下限 |
| 内存 | 每 Wrapped 48 B + 控制块 16 B | `ErrorImpl` 薄指针 + vtable + backtrace，≥48 B | 内联 8 B（无 payload） | vs anyhow ≈1.0×；vs absl 必然更大 |

物理下限：`Wrap` 实测 79.6 ns（12.55 Mops/s 倒数）= 1 次分配（≈40–50 ns，glibc）＋ 2 次原子（≈2–4 ns）＋ 构造/返回；`HasErrorCode` 1.87 ns ≈ 2–3 次 L1 读。**≤1.1× 仅在「同为空堆/同引用计数模型」时成立**；与 absl 内联小状态相比的差距是架构选择（我们要求不可变 + 图查询），不是本轮可实现项。

### 10.6 本轮未做 / 风险

- **真库链接对照**（rustc/cargo/absl-status 缺失）：未做，报告 §10.5 已给替代与物理下限。
- **perf stat IPC**：WSL2 无 `perf_event`；cachegrind 替代。
- **全量主库构建**：`error.hpp` 为核心头，本轮只编 `tests/error` 独立工程 15 target + 4 个新测试；未触发主库全量重编（预算外），风险：其他模块若依赖 `WrappedError::Message` 的旧「32 层截断」行为会观察到更完整文本（行为更正确，未发现测试依赖截断）。
- **C-01/C-02/C-04 已修**：见 `error-gap.md` §0 二次滚动，旧报告的「未修」结论已过时。
- **回滚**：4 个 commit 可逐个 revert；`context.hpp` 为新增文件，删除即回滚；`error.hpp` 改动仅 `WrappedError::Message` 与两处查询快路径，可用 `git revert 3bc792d 876adb5`。

## 11. 结论（2026-11-29 更新）

- **架构**：新增结构化上下文（0 处注册、不改 `Error` 接口）、As/Has 零分配快路径、深链迭代展平（C-03 关闭）、跨上下文 scope 合并；6 项自检齐全（§10.1）。
- **性能**：根命中查询 5.2×/23.8×；深链 Message 无递归；Wrap 12.55 Mops/s、CV 4.93%。
- **正确性**：15/15 ctest、69,142 checks；L2 3×1e6、L3 10 万 seed/628,112 节点、L4 3 场景、L5 6 线程/99,876 节点、L6 红 4→绿 0。
- **保留**：⑮ 真库对照因环境缺失未做（给源码级 5 维 + 物理下限）；⑭ 无双窗口 A/B；⑥ 无 IPC。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | `include/go2cpp/error/error.hpp:1241`：`if (const auto found = std::dynamic_pointer_cast<const Plain>(root))` → `...; false)`（禁用 `As<T>` 根命中快路径） |
| 红 | `g++ -std=c++17 -O2 -pthread -Iinclude tests/error/test_error_as_fastpath.cpp -o /tmp/t_error && /tmp/t_error` → **checks=12 failures=2** |
| 还原 | `git checkout -- include/go2cpp/error/error.hpp` |
| 绿 | 同命令 → `checks=12 failures=0` |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。

## L6 变异（2026-11-30，B4 补齐 @298ccbd）

| 项 | 证据 |
|---|---|
| 变异点 | ： → （禁用  根命中快路径） |
| 红 |  → **checks=12 failures=2** |
| 还原 |  |
| 绿 | 同命令 →  |

**结论**：改坏→红→还原→绿成立；变异已还原，工作区无该文件改动。
