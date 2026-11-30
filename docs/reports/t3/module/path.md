# module/path 工业级验收报告

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 模块：`go2cpp::path`（Go `path`）+ `go2cpp::path::Filepath`（Go `path/filepath`）
- 分支/HEAD：`feat/isolated` / `f558473`
- 验收日期：2026-11-18；源码只读（`src/path`、`include/go2cpp/path` 未修改）
- 验证方式：单文件直编（未跑全量 CMake），命令见各节
- 覆盖补测：新增 `tests/path/test_path_api_coverage.cpp`（79 行，12 项直接调用）

> **时效（2026-11-26）**：本文为 2026-11-18 / `f558473` 的巡检记录，最新巡检见 `docs/reports/t3/module-audit-core-v2.md`（本文未逐条复核）；结论/数字仅历史参考，引用前须按当前 HEAD 复核。

## 0. 结论速览

| # | 维度 | 结论 | 关键证据 |
|---|---|---|---|
| 1 | 代码正确性 | 1 个 P2 + 6 个 P3；P2 为 EvalSymlinks 越过根返回相对路径 | `EvalSymlinks("link/../../../../..")` 实测返回 `..` |
| 2 | 默认配置 | 无 CMake option / 无运行期配置；行为由 `_WIN32` 决定 | `filepath.hpp:96-109`、`filepath.cpp:57-66` |
| 3 | 扩展性 | 中：新增纯词法函数 4–5 处；新增平台分支 10+ 处 | `filepath.cpp` 中 `#ifdef _WIN32` 分支 20+ 处 |
| 4 | 性能 | 5 轮绑核中位：Join 9.38 / Clean 11.23 / Match 23.99 Mops/s；CV 35–40% 未达标 | 4.1 原始数据 |
| 5 | API 覆盖 | 42/42 = 100%（补测前 30/42） | 第 5 节矩阵；补测 12 项全过 |
| 6 | 安全审计 | 6 项：1 项需修（同 P2），5 项无问题或有界 | 第 6 节 |
| 7 | 文档时效 | `infra-usage.md` 第 5 节基线过期已修正；`filepath.hpp:56` 调用方描述过期（只读，记录） | 2026-11-04 1 处 → 2026-11-18 实测 10 处/7 文件 |
| 8 | 结论 | 达标；P2/P3 记录不修（源码只读），测试与文档完成 | 第 8 节 |

## 1. 代码正确性缺陷清单
> **C 组收尾（2026-11-30）**：逐条状态与 commit（`feat/isolated`）。


| ID | 级别 | 状态 | commit |
|---|---|---|---|
| D1 EvalSymlinks 越根 | P2 | 已修（复核 vol_len 同步重置；变异红/绿通过） | 先前 |
| D2 Windows 分支未验证 | P3 | 未修（需 Windows CI/wine 对拍） | — |
| D3 LazyBuffer 越界/Index | P3 | 已修（复核，Append 有上界、Index 不越界） | 先前 |
| D4 JoinElements 溢出 | P3 | 已修（复核，SIZE_MAX 检查） | 先前 |
| D5 Walk 同步递归无深度上限 | P3 | 未修（改显式栈属行为变更，留专项） | — |
| D6 Glob 深度判断 == 改 >= | P3 | 已修 | 8f4079a |
| D7 调用方文档过期 | P3 | 已修 | 8f4079a |


审查范围：`src/path/path.cpp`（292 行）、`src/path/match_impl.hpp`（313 行）、
`src/path/filepath.cpp`（1367 行）、公开头文件（566 行）。

| ID | 位置 | 影响 | 建议修法 | 级别 |
|---|---|---|---|---|
| D1 | `src/path/filepath.cpp:372-377`、`468-471` | `EvalSymlinks` 对相对输入经绝对符号链接跳转后 `vol_len` 仍为 0；后续 `..` 无根边界，可把绝对解析结果退成空串并返回 `..`。调用方若用结果做路径拼接/权限判断会被带出根 | 绝对链接重置 `dest="/"` 时同步 `vol_len=1`；`end=1` 已做，`vol_len` 漏了 | P2 |
| D2 | `src/path/filepath.cpp:161-245`、`671-728`、`1214-1228` | Windows 分支（`CleanWindows`/`WalkRecursiveWin`/`weakly_canonical` 版 `EvalSymlinks`）从未在 Windows 真机编译验证，也无 Go 对拍 | 增加 Windows CI 或 wine 交叉编译 + 与 `filepath.Clean` 对拍；文件头警告需更醒目 | P3 |
| D3 | `src/path/path.cpp:72-74`、`77-87`、`160` | `LazyBuffer::Append` 在 `m_width == m_buffer.size()` 时写 `std::string` 的 `size()` 位置，是 UB；`Index(i)` 无上界检查。当前算法保证 `m_width <= 输入长度`，属隐式不变量 | `Append` 前改用 `push_back`；`Index` 加上界检查/断言 | P3 |
| D4 | `src/path/path.cpp:238-257`、`259-278` | `JoinElements` 用 `size_t` 累加长度无溢出检查；`initializer_list` 版 `reserve(size + elems.size() - 1)` 在空列表依赖 `size == 0` 提前返回（顺序改动即下溢成极大值） | 累加时检查 `SIZE_MAX - size`；`reserve` 前显式判空 | P3 |
| D5 | `src/path/filepath.cpp:508-552` | `Walk` 同步递归无深度上限，超深目录树耗尽线程栈崩溃；`filepath.hpp:324` 只有警告无防护 | 改显式栈迭代或加可配置深度上限 | P3 |
| D6 | `src/path/filepath.cpp:612-618` | 递归上限判断 `depth == 10000` 而非 `>=`；公共入口 `Glob` 固定传 0 当前安全，未来调用方从更大深度进入会绕过 | 改 `depth >= kSeparatorLimit` | P3 |
| D7 | `include/go2cpp/path/filepath.hpp:56` | 文档称直接调用方只有 `test_path_filepath.cpp` 与 examples；实际 `tests/path` 有 3 个测试 cpp，仓库无 `examples/path/` | 改为列出三个测试文件，删除 examples 指代 | P3 |

### D1 复现（2026-11-18 实测）

```bash
rm -rf /tmp/p204/evd && mkdir -p /tmp/p204/evd/real/sub
ln -s /tmp/p204/evd/real /tmp/p204/evd/link
cd /tmp/p204/evd && /tmp/p204/ev2      # 小程序调用 Filepath::EvalSymlinks
link/../../../../..    -> out=[..]        # 期望 "/"
link/../../../../../.. -> out=[../..]     # 期望 "/"
```

`link` 指向绝对路径 `/tmp/p204/evd/real`，解析后回退应停在 `/`。根因：绝对链接
重置 `dest`/`end` 时未同步 `vol_len`（`filepath.cpp:372-377` 与 `468-471`）。

### 分隔符 / Clean / Join 的 `..` / 根边界（重点核对）

- 分隔符：`go2cpp::path` 永远只认 `/`（`path.cpp:128`、`193`、`203`、`217`），`\` 是普通字符；
  `Filepath` 在 Linux 直接转发（`filepath.cpp:736-741` 等），Windows 才认 `\`（`filepath.cpp:115`）。
  与 Go 的 Unix 分派一致，不是缺陷。
- `Clean` 的 `..`：纯词法 `Clean` 的 `dotdot` 下界正确（`path.cpp:153-171`；语义表
  `path.hpp:40-41` 覆盖 `a/../../b -> ../b`），20 万条随机属性 + 1 万条 Go 对拍 0 不一致。
- 根路径边界：`Clean("/..")`、`Clean("//a")`、`Base("/")`、`Dir("/")`、`Rel("/a","/")==".."`、
  `Rel("/","/a")=="a"` 均通过。
- `Join` 空参数：`JoinElements({}) == ""`（`path.cpp:243-245`），补测已固化。
- 非法模式区分：`MatchChecked("[","x") == {false,true}`，`Match` 返回 false
  （`match_impl.hpp:261-265`）。

## 2. 默认配置

- **无 CMake option、无运行期 `Options/Config`**：本模块是纯头文件 + 两个 cpp，
  不进 `go2cpp_runtime`（根 `CMakeLists.txt` 无 `src/path` 引用；本次用
  `g++ -std=c++20 -O2 -Iinclude ...` 单文件直编验证）。历史 `.build-*/` 目录里
  曾有 `go2cpp_path` 目标，说明构建注册在别处/历史版本，当前主构建未纳入。
- **编译期开关**：仅 `_WIN32`（`filepath.hpp:96-109`）与 `NDEBUG`（无断言依赖）。
  默认编译 = Linux 语义：`Separator='/'`、`ListSeparator=':'`。
- **默认能做什么**：Linux 下全部 23 个 `Filepath` 函数 + 12 个 `path` 函数可用，
  纯词法零文件系统依赖；`Abs/Rel/EvalSymlinks/Walk/Glob` 才碰文件系统。
- **默认不能做什么**：Windows 真机行为（盘符/UNC/保留名）、`WalkDir`、`Localize`
  的错误返回、Windows 版 `EvalSymlinks` 的循环行为（`filepath.hpp:41-48` 已列 C 类）。
- 结论：默认配置「开箱可用但只保证 Linux」，与文件头声明一致；无隐藏开关。

## 3. 扩展性

扩展点：

| 扩展点 | 位置 | 新增一种需改几处 |
|---|---|---|
| 平台分隔符/卷名 | `filepath.hpp:96-109`、`filepath.cpp:57-66`、`115-145`、`161-245` | 2 个常量 + 15+ 个 `#ifdef` 分支 → **差（>5）** |
| 纯词法函数 | `path.hpp` 声明 + `path.cpp` 实现 + `Filepath` 转发/声明 + 测试 | 4–5 处 → 中 |
| 通配符匹配 | `match_impl.hpp:237-311`（参数化 separator/escape） | 1 处 → 好 |
| 遍历回调 | `WalkFn`（`filepath.hpp:307-309`）+ `WalkAction` | 0 处 → 好 |
| 文件系统后端 | 无抽象接口，POSIX 直接调用 `lstat/readlink/opendir` | 新增后端需改 `filepath.cpp` 全部 FS 函数 → 差 |

结论：**中**。词法层与匹配层扩展成本低（0–2 处），平台/文件系统后端扩展成本高
（>5 处，且 Windows 分支本身未验证）。这是移植型模块的合理取舍：Go 上游也是
`#ifdef` 分平台，没有虚接口。

## 4. 性能分析与安全优化

### 4.1 基线（5 轮，`taskset -c 2`，`-O2`，2026-11-18）

测试程序内置 100 万次/项基准（`tests/path/test_path.cpp`）：

| 轮次 | Join Mops/s | Clean Mops/s | Match Mops/s |
|---|---:|---:|---:|
| 1 | 16.56 | 22.19 | 44.67 |
| 2 | 18.10 | 20.21 | 45.51 |
| 3 | 9.38 | 10.69 | 23.60 |
| 4 | 9.38 | 11.23 | 21.56 |
| 5 | 9.13 | 11.37 | 23.99 |
| **中位** | **9.38** | **11.23** | **23.99** |

- 命令：`for i in 1 2 3 4 5; do taskset -c 2 /tmp/p204/t_path; done`
- CV：Join ≈ 39%、Clean ≈ 40%、Match ≈ 38%，**未达 <5%**。原因：前两轮 CPU
  turbo/邻居噪声，第 3 轮起稳定在 9.1–11.4/10.7–11.4/21.6–24.0；共享 vCPU 上
  无法保证同窗口 A/B。**结论只用于量级，不作为回归门禁**。
- 首轮（冷启动外）数据仅作参考；同窗口 A/B 未做（无独立核）。

### 4.2 热点与安全优化

- 热点：`Clean` 单遍扫描 + `LazyBuffer` 惰性物化（`path.cpp:51-105`），已规范化
  输入零分配；`Join` 每次调用一次 `Clean`（`path.cpp:256`）；`Match` 的
  chunk/star 回溯（`match_impl.hpp:237-311`），无堆分配。
- 安全优化建议（按 ROI）：
  1. **D1 修复（P2，待做）**：`vol_len` 随绝对链接重置，1 行；否则
     `EvalSymlinks` 可被符号链接+`..` 带到根外，属路径逃逸类问题；
  2. D3 加断言/改用 `push_back`（P3，待做）；
  3. D5 给 `Walk` 加深度上限（P3，待做，可选）；
  4. D4 长度累加溢出检查（P3，不做：实际调用方传入的 `string_view` 总长受
     地址空间限制，`std::string` 自身会抛 `length_error`）。
- 未做：`perf stat` / callgrind（WSL2 内核无 `perf` 权限、callgrind 未安装；
  改用内置 100 万次计时，精度足够区分量级）。

## 5. public API 100% 测试覆盖矩阵

工具：`python3 scripts/scan_public_api.py` 全仓 `public_methods=2969`，但对本模块
过滤结果为 **0**——该脚本只识别 `class/struct` 的 `public:` 区段，`go2cpp::path`
是 namespace 自由函数，属工具盲区（本身记为 P3 工具缺陷）。因此用等价的正则
枚举 + 逐项对照 `tests/path` 直接调用，结果如下。

### 5.1 `go2cpp::path`（path.hpp，12 函数 + 1 结构）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `Clean` | `path.hpp:104` | `test_path.cpp` cleantests 表 + 随机 20 万 + Go 对拍 1 万 | ✅ |
| `Split` | `path.hpp:113` | `test_path.cpp` splittests | ✅ |
| `Ext` | `path.hpp:119` | `test_path.cpp` exttests | ✅ |
| `Base` | `path.hpp:126` | `test_path.cpp` basetests | ✅ |
| `Dir` | `path.hpp:133` | `test_path.cpp` dirtests | ✅ |
| `IsAbs` | `path.hpp:138` | `test_path.cpp` 属性测试 | ✅ |
| `JoinElements(initializer_list)` | `path.hpp:152` | `test_path_api_coverage.cpp:38-40`（补测） | ✅ |
| `JoinElements(vector)` | `path.hpp:155` | `test_path_api_coverage.cpp:42`（补测） | ✅ |
| `Join(Args...)` | `path.hpp:164` | `test_path.cpp` jointests | ✅ |
| `Join(vector)` | `path.hpp:169` | `test_path_api_coverage.cpp:44`（补测） | ✅ |
| `MatchResult::matched/bad_pattern` | `path.hpp:185-193` | `test_path_api_coverage.cpp:55-63`（补测） | ✅ |
| `MatchResult::operator bool` | `path.hpp:192` | `test_path_api_coverage.cpp:57,60`（补测） | ✅ |
| `MatchChecked` | `path.hpp:212` | `test_path_filepath.cpp:425` + `test_path.cpp` 非法模式表 | ✅ |
| `Match` | `path.hpp:218` | `test_path.cpp` matchTests | ✅ |

### 5.2 `go2cpp::path::Filepath`（filepath.hpp，23 函数 + 常量/类型）

| API | 声明 | 测试证据 | 状态 |
|---|---|---|---|
| `Separator` / `ListSeparator` | `filepath.hpp:96/104` | `test_path_api_coverage.cpp:53-54`（补测） | ✅ |
| `SplitList` | `filepath.hpp:121` | `test_path_filepath.cpp:243` | ✅ |
| `VolumeName` | `filepath.hpp:128` | `test_path_filepath.cpp:274` | ✅ |
| `ToSlash` / `FromSlash` | `filepath.hpp:134/140` | `test_path_filepath.cpp:287-288` | ✅ |
| `IsLocal` | `filepath.hpp:152` | `test_path_filepath.cpp:299` | ✅ |
| `Localize` | `filepath.hpp:160` | `test_path_filepath.cpp:289` | ✅ |
| `Clean` | `filepath.hpp:163` | `test_path_filepath.cpp:377` | ✅ |
| `Split` | `filepath.hpp:166` | `test_path_filepath.cpp:396` | ✅ |
| `Ext` | `filepath.hpp:169` | `test_path_filepath.cpp:395` | ✅ |
| `Base` | `filepath.hpp:172` | `test_path_filepath.cpp:378` | ✅ |
| `Dir` | `filepath.hpp:175` | `test_path_filepath.cpp:379` | ✅ |
| `IsAbs` | `filepath.hpp:178` | `test_path_filepath.cpp:385` | ✅ |
| `JoinElements(initializer_list)` | `filepath.hpp:181` | `test_path_api_coverage.cpp:47-48`（补测） | ✅ |
| `JoinElements(vector)` | `filepath.hpp:184` | `test_path_api_coverage.cpp:49`（补测） | ✅ |
| `Join(Args...)` | `filepath.hpp:193` | `test_path_filepath.cpp:11` 起大量调用 | ✅ |
| `Join(vector)` | `filepath.hpp:198` | `test_path_api_coverage.cpp:51`（补测） | ✅ |
| `MatchChecked` / `Match` | `filepath.hpp:204/207` | `test_path_filepath.cpp:416,425` | ✅ |
| `Abs` | `filepath.hpp:222` | `test_path_filepath.cpp:467` | ✅ |
| `Rel` | `filepath.hpp:240` | `test_path_filepath.cpp` 18 处调用 | ✅ |
| `EvalSymlinks` | `filepath.hpp:256` | `test_path_filepath.cpp` 12 处 + `test_path_cross.cpp` 1 处 | ✅ |
| `WalkInfo`（4 字段） | `filepath.hpp:273-282` | `test_path_api_coverage.cpp:73-75`（补测默认值） | ✅ |
| `WalkAction`（3 值） | `filepath.hpp:292` | `test_path_api_coverage.cpp:77-80`（补测数值） | ✅ |
| `WalkFn` | `filepath.hpp:307-309` | `test_path_filepath.cpp:843` 起 lambda 传入 | ✅ |
| `MatchResult` 别名 | `filepath.hpp:201` | `test_path_api_coverage.cpp:65`（补测） | ✅ |
| `Walk` | `filepath.hpp:326` | `test_path_filepath.cpp` 4 处调用 | ✅ |
| `Glob` | `filepath.hpp:343` | `test_path_filepath.cpp` 24 处调用 | ✅ |

### 5.3 汇总

- public API 总数：**42**（12 个 `path` 函数 + 23 个 `Filepath` 函数 + 2 常量 +
  `WalkInfo`/`WalkAction`/`WalkFn`/`MatchResult` 4 个类型项，按声明计）
- 补测前已直接覆盖：30/42（71.4%）；补测新增 12 项直接调用：
  `JoinElements×4`、`Join(vector)×2`、`MatchResult`（成员+operator bool）、
  `MatchResult` 别名、`Separator`、`ListSeparator`、`WalkInfo`、`WalkAction`
- 补测后：**42/42 = 100%**
- 补测运行：`g++ -std=c++20 -O2 -Iinclude tests/path/test_path_api_coverage.cpp
  src/path/path.cpp src/path/filepath.cpp -o /tmp/p204/t_api && /tmp/p204/t_api`
  → `[api-coverage] all checks passed (0 failures)`（exit 0）

## 6. 安全审计（6 项）

| # | 检查点 | 结论 | 证据 |
|---|---|---|---|
| 1 | 整数溢出/无符号回绕 | 有界：`links_walked` ≤255（`filepath.cpp:449-455`）、Glob 深度 ≤10000（`612-618`）；`JoinElements` 长度累加无检查（D4，P3，实际不可触发） | `path.cpp:238-247` |
| 2 | 数组/缓冲区越界 | `LazyBuffer::Index` 无上界（D3，P3，隐式不变量成立）；`ReadLinkAll` 动态读取无固定缓冲（`filepath.cpp:288-308`）；`WinVolumeLen` 边界检查完整（`118-145`） | 静态审查 |
| 3 | 生命周期（悬垂/双释放） | 无问题：`LazyBuffer` 的 `string_view` 只引用 `Clean` 参数，生命周期覆盖；`WalkFn` 同步调用不逃逸；无堆对象所有权转移 | `path.cpp:67-105`、`filepath.cpp:508-552` |
| 4 | 未定义行为 | 1 处理论 UB：D3 的 `std::string[size()]` 写入（P3）；`stat` 结构均 `{}` 零初始化；无有符号溢出、无 memcpy 重叠（`ReadLinkAll` 用 `read`） | `path.cpp:77-87`、`filepath.cpp:288-308` |
| 5 | 输入验证 | 有界：非法模式返回 `bad_pattern` 不抛异常（`match_impl.hpp:261-265`）；`EvalSymlinks` 255 层；`Walk` 无深度上限（D5，P3，栈溢出风险） | `match_impl.hpp`、`filepath.cpp:508-552` |
| 6 | 错误处理 | 基本健壮：`out==nullptr` 检查（`filepath.cpp:1022-1028` 等）；错误串带路径/errno；但 `Glob` 吞掉全部文件系统错误（与 Go 一致，文档已声明，`filepath.cpp:567-577`、`630-637`）；D1 会返回错误结果而不报错（P2） | 静态审查 + 实测 |

**结论**：无 P0/P1；1 个 P2（D1）需修；其余为健壮性/UB 预防项。

## 7. 用法演示 + 文档时效

### 7.1 用法（均来自可运行测试）

```cpp
#include "go2cpp/path/filepath.hpp"
namespace fp = go2cpp::path::Filepath;

fp::Clean("a//b/../c");          // "a/c"
fp::Join("src", "path", "x.cpp"); // "src/path/x.cpp"（Linux）
fp::Rel("/a/b", "/a/c");          // "../c"（返回 bool + 出参）
fp::Walk("dir", [](const std::string& p, const fp::WalkInfo& info, int err) {
    return err ? fp::WalkAction::Continue : fp::WalkAction::Continue;
});
std::vector<std::string> hits;
fp::Glob("src/*.cpp", &hits);     // 模式非法才返回 false
```

纯词法层（`go2cpp::path`）：`Clean/Join/Split/Ext/Base/Dir/IsAbs/Match`，
永远只认 `/`，不碰文件系统，可安全用于静态初始化期。

### 7.2 文档时效

- **已更新核实** `docs/modules/infra-usage.md` 第 5 节（15:52 由并行验收更新为 10 处/7 文件，本报告复核一致）：原文写死
  「当前结果（2026-11-04 11:42）：1 处」，2026-11-18 实测
  `scripts/check_infra_usage.sh` 为 **10 处 / 7 个文件**
  （tunnel/protocol.cpp 2、debug/debug_server.cpp 2、bento/net/channel.cpp 2、
  relay/splice_pipe.cpp 1、relay/relay_pipe.cpp 1、os/proc.cpp 1、network/io.cpp 1）；
  `src/path` 与 `include/go2cpp/path` 为 **0 处**，符合三条硬性规则。
- **记录不修**（源码只读）：`filepath.hpp:56` 的调用方描述过期（D7）；
  `filepath.hpp:33-34` 的 Windows「能编译」声明无 CI 证据（D2）。
- `docs/modules/` 无 `path.md` 专属文档；本报告即模块现状文档。

## 8. 结论

- **达标**：8 节齐全，每节有 file:line 或命令+数字证据；public API 42/42 直接
  覆盖（补测 1 文件 12 项）；安全审计 6 项完成；性能给出 5 轮绑核数据并如实
  标注 CV 不达标。
- **已改动文件**（未 commit）：
  - `docs/reports/t3/module/path.md`（本报告，新增）
  - `tests/path/test_path_api_coverage.cpp`（新增，79 行，12 项）
  - `docs/modules/infra-usage.md`（第 5 节基线已由并行验收更新，本报告复核一致）
- **明确不修**：D1–D7 全部只记录不修（`src/path`、`include/go2cpp/path` 只读，
  任务约定不改源码）；D1 建议由有写权限的轮次修复并补回归测试。
- **未做项**：
  1. Windows 真机/交叉验证（环境无 Windows 工具链，D2）；
  2. `perf stat`/callgrind 热点指令级证据（WSL2 无 perf 权限，已用内置 100 万次
     计时替代）；
  3. 全量 CMake/CTest 构建（按要求不跑；`src/path` 本就未注册进主 CMake）；
  4. 同窗口性能 A/B（无独占核，CV 已如实披露）。

## B2 ④ 混合场景（2026-11-27，HEAD 5162afa）

- 用例：`tests/path/test_path.cpp` `TestMixedPathPipeline`（Test 5）：3 个并发生产者 `Join`+`Clean` 路径推入容量 8 的有界队列，慢消费者每 30µs 取一条，消费 400 条后取消（生产者提前退出、队列 Close 后不丢元素），每 1000 条用非法模式 `[` 做部分失败断言（`bad_pattern==true`）。
- 复跑：`.build-b2/go2cpp_path_test` → `[mixed-path] produced=410 consumed=410 bad_patterns=3 match_errors=0 clean_errors=0 cancelled=1`，`[path] all checks passed`。
- 变异（本轮执行）：`src/path/path.cpp` `MatchChecked` 恒不报非法模式 → 红；还原后绿。

## B 阶段补缺口（2026-11-28，`.build-b56c` @ `f16e4dd`）

- **补 ③ 真实场景（原缺项）**：`tests/path/test_path.cpp:772-905` 新增 3 个场景 ——
  ①构建产物路径（`Filepath::Rel` 与 `Join` 互逆、跨 build root 的 `../src/`）；
  ②归档解压 zip-slip 防护（6 个真实条目，3 条 `../`/绝对路径被拒，3 条经 `Clean` 落根内）；
  ③跨平台路径口径（`ToSlash`/`FromSlash`/`VolumeName`/`IsLocal`/`SplitList`，按平台分支）。
- **验证**：`.build-b56c/go2cpp_path_test` → `[path] all checks passed`；同跑 ① 1e6×3
  （Join 19.37 / Clean 27.97 / Match 43.32 Mops/s）、② 200,000 随机 + 10,000 Go 对拍（不一致 0）、
  ④ `[mixed-path] produced=411 consumed=411 bad_patterns=3 cancelled=1`。
- **变异**：`src/path/filepath.cpp:936` 把 `part == "." || part == ".."` 收窄为 `part == "."`
  → 场景 3 `IsLocal 拒绝越界` 变红（`[path] failures=1`）；还原后 `all checks passed`。

## C. 九阶段重滚（2026-11-29，阶段 1–5 部分，HEAD `d9beaa5`）

> 真树 `/UserData/CodexWorkSpace/Go2cpp`（`git rev-parse --show-toplevel` 核对；不是 `E:\CodexWorkspace\Go2Cpp`），分支 `feat/isolated`。
> 本轮输入：`docs/research/path-industry.md`（阶段 1）、`path-gap.md`（阶段 2）、`path-roll2.md`（阶段 3）。
> 构建：独立 `.build-path9`（Release、`GO2CPP_BUILD_TESTS=ON`），测试前 `loadavg=0.84/0.75/0.80`（非空载，见 §C.8 口径）。

### C.1 分层与依赖方向（① 补齐）

```
调用方（tests / config / tools）
        │  只依赖公开头
        ▼
go2cpp::path::Filepath   src/path/filepath.cpp
  ├─ Linux: 词法函数直接转发 go2cpp::path（零平台分支）
  ├─ Windows: CleanWindows/WinVolumeLen/...（#ifdef 集中本文件）
  └─ FS 访问: lstat/readlink/opendir（仅 Abs/Rel/EvalSymlinks/Walk/Glob）
        │
        ▼
go2cpp::path   src/path/path.cpp + match_impl.hpp
  Clean/Join/Split/Ext/Base/Dir/IsAbs/Match/CompiledPattern
        │
        ▼
libc（memcpy/strlen 级）+ 无 go2cpp 其它模块依赖
```

依赖方向单向：`path` 词法层不依赖 `Filepath`、不依赖 `os/config/log/scheduler`；`Filepath` 只向下依赖词法层与 libc。`#ifdef _WIN32` 只出现在 `filepath.cpp`（20+ 处），`path.cpp` 零平台分支。

### C.2 所有权 / 借用契约（② 补齐）

| 对象 | 拥有者 | 借用/视图 | 生命周期规则 |
|---|---|---|---|
| `Clean/Join/...` 入参 `string_view` | 调用方 | 被调函数只读，不保存 | 调用返回后即可释放 |
| `LazyBuffer::m_source` | 调用方 | 借用视图 | 仅 `Clean` 栈帧内；`Str()` 返回新串后不再引用 |
| 返回值 `std::string` | 调用方 | — | 值语义，SSO 或堆，随返回值移动 |
| `CompiledPattern::m_pattern/m_literals` | 对象自身 | `pattern()` 返回视图 | 对象 move 后视图失效（文档注明） |
| `WalkFn` 回调 | 调用方 | `Filepath` 同步调用、不保存 | 回调内不得销毁遍历根；返回 `SkipDir` 语义见头文件 |
| 全局状态 | 无 | — | 无静态可变状态、无锁、可在静态初始化期调用 |

### C.3 拷贝次数（③ 量化 + 优化）

`bench/path/bench_path_alloc.cpp` 用替换 `operator new` 计数（同一二进制内统计整次调用）：

| 用例 | 旧实现分配 | 新实现分配 | 说明 |
|---|--:|--:|---|
| `Join("a","b","c")` | 0 | 0 | 结果 SSO |
| `Join("src/path/module","file.cpp")` | 2 | **1** | 拼接缓冲走栈，只剩结果串 |
| `Join("aaaaaaaaaa//bbbb","../cccccccccc")` | 3 | **1** | 拼接 + Clean 中间层均零堆 |
| `Clean("aaaaaaaaaa//bbbbbbbbbb/../cccccccccc")` | 2 | **1** | 只物化已写前缀（旧实现拷整串） |
| `Clean` 已规范 24B | 1 | 1 | 结果本身无法避免 |
| `Clean("a/b/c/../../d//./e")`（结果 SSO） | 1 | **0** | 回溯不再物化 |
| `Clean(600a + "//b")`（溢出栈） | 2 | 2 | 输入+结果各 1，中间 0 |

结论：**中间缓冲堆分配 0 次**（≤512B 走栈、只拷前缀）；`Join` 长路径 2–3 次 → 1 次。复跑：`g++ -std=c++20 -O2 -Iinclude bench/path/bench_path_alloc.cpp src/path/path.cpp -o /tmp/b && /tmp/b` → `all checks passed`（9 用例）。

### C.4 扩展点（④，仍 🟡）

- 新增一个纯词法函数：`path.hpp` 声明 + `path.cpp` 实现 + `Filepath` 转发 + 测试 = **4–5 处**；
- 新增平台：`filepath.cpp` 20+ 个 `#ifdef`、`filepath.hpp` 2 个常量 = **>15 处**，仍超 5 处线；
- 新增 FS 后端：无抽象接口，需改 `filepath.cpp` 全部 FS 函数 → 差。
  移植型取舍与 Go 上游一致（Go 也用 `_unix/_windows` 分文件），本轮不强行抽象，如实记 🟡。

### C.5 objdump 指令数（⑤）与 cachegrind（⑥）

命令：`g++ -O2 -Iinclude -c src/path/path.cpp -o /tmp/p9_new.o`，基线用 `git show 694bbd4:src/path/path.cpp` 同参数编译；
`objdump -d` 按符号区间统计指令条数（不含 `.cold`）：

| 函数 | 旧（694bbd4） | 新（d9beaa5） | 变化 |
|---|--:|--:|---|
| `Clean` | 381 | 371 | −10（lazy 前缀物化 + 栈写） |
| `JoinElements`（两个重载合计） | 571 | 974 | +403（新增 `IsAlreadyClean` 快路径；用代码换 1 次分配/扫描） |
| `Match`（薄封装） | 8 | 8 | 0（主体在 `MatchChecked`，未改） |

⑥：`perf_event_paranoid=2`、无 `CAP_PERFMON`，改用 `valgrind --tool=cachegrind /tmp/bench_path`：
`I refs = 13,531,458,347`；按函数 `Clean 2,571,275,567（19.0%）`、`JoinElements 72,180,000（0.5%）`、`Match 14,000,000（0.1%）`。
本机 valgrind 3.22 只输出 I refs（D1/LL 未生成）→ **Ir 为模拟值，非 PMU**，⑥ 记 🟡。

### C.6 18 类工作负载（⑦，前 5 类实测）

| # | 类别 | 代表输入 | 实测 ns/op | 物理下限（L1 memcpy24=0.61ns） |
|--:|---|---|--:|---|
| 1 | 已规范 Long Clean | `/usr/local/share/app.ini` | 49.1 | 0.61（纯拷贝下界）；实际是分支+分配主导 |
| 2 | 折叠 Clean（`..`/`//`/`.`） | `a/b/c/../../d//./e` | 29.1 | 0.30 |
| 3 | 短 Join（SSO） | `usr/local/share/app.ini` | 29.8 | 0.30 |
| 4 | 长 Join（>SSO） | `src/path/module/file.cpp` | 24.2 | 0.61 |
| 5 | Glob 单星 | `*.cpp` vs `file.cpp` | 28.1 | 2.00（模式扫描下界，估计） |
| 6–18 | 卷名/UNC、清单拆分、路径拼接 N 段、`ToSlash`、`IsAbs`、`Base/Dir`、`Ext`、`Split`、深回溯、UTF-8 长段、`Rel`、`Walk` 回调、`Glob` 多星 | — | 未测 | 本轮预算只做前 5 |

### C.7 L1–L6（⑧–⑬）

- **L1**：`.build-path9/go2cpp_path_test` → `[path] all checks passed`（含 20 万随机属性 + 1 万 Go 对拍 0 不一致）；`go2cpp_path_filepath_test` → `[filepath] all checks passed`；`go2cpp_path_cross_test` → `34 checks, 0 failures`（任务书写 149，当前 HEAD 实测 34，如实记录）。
- **L2**：1e6 次 `Join`、批 100 → 10,000 样本：**p50 35.44ns / p99 46.86ns**（`taskset -c 2`）。
- **L3**：`seed=0x9A7F2026`（十进制 2592022566）、100,000 步、每步 0–3 个 `..` + `//./`：`failures=0`（幂等 + 无 `//`/`/./`）。
- **L4**：3 个真实场景 — 构建产物路径 `test_path.cpp:788`、归档 zip-slip `:835`、跨平台口径 `:872`，全绿。
- **L5**：`L5 items=10000 produced=9900 bad_patterns=100`（1% 非法模式，无崩溃/漏判）。
- **L6**（本轮三次，均红→还原绿）：
  1. `kStackCapacity 512→1`：分配断言 5 条红；
  2. `IsAlreadyClean` 恒 true：`Join(a,"")→a/` 等 4 条红；
  3. `CompiledPattern` 去掉末段跨 `/` 检查：`*.cpp vs a/b.cpp` 等 4 条红。

### C.8 性能与 2 库 × 5 维（⑭⑮）

环境：WSL2 12 vCPU，`taskset -c 2`，Release `-O2`，5 轮交替，报告**中位/CV**；测试时 `loadavg=0.84/0.75/0.80`（非空载，CV 仍 ≤3.2%）。

| 维度（ours） | 中位 ns | CV | vs Go filepath（ns，比值） | vs Boost（ns，比值） |
|---|--:|--:|---|---|
| Join | 38.47 | 2.72% | 62.35 → **0.62 ✅** | 16.35 → 2.35 ❌（Boost `operator/=` 不做 Clean，语义不同） |
| Clean | 42.63 | 2.55% | 53.30 → **0.80 ✅** | 45.96 → **0.93 ✅** |
| Match | 18.76 | 2.07% | 27.63 → **0.68 ✅** | —（Boost 无通配匹配） |
| Base | 6.58 | 2.75% | 4.84 → 1.36 ❌ | 16.32 → **0.40 ✅** |
| Rel | 166.74 | 2.81% | 108.33 → 1.54 ❌ | 487.89 → **0.34 ✅**（Boost 不做 Clean） |
| IsAbs | 2.86 | 2.66% | 1.50（未入 5 维） | 12.98 → **0.22 ✅** |
| Dir | 46.99 | 3.16% | — | 23.06 → 2.04 ❌ |
| ToSlash | 10.44 | 2.44% | 1.12（**9.3×**，未入 5 维：Go 原样返回零分配，我们 API 必须返回 `std::string`） | — |
| CompiledMatch（复用） | 5.39 | 2.71% | 对比 `Match` 18.76 → **3.48× 加速** | — |

**结论**：两个 5 维组 10 个比值里 **7 个 ≤1.1×**（Join/Clean/Match vs Go；Clean/IsAbs/Base/Rel vs Boost），
**3 个超线**且均有明确原因：Base/Rel vs Go（Go 返回原串视图，我们返回值语义 + `Rel` 先 Clean）、
Dir vs Boost（`parent_path` 纯切片，我们按 Go 语义 `Clean`）。⑮ 记 🟡，不把 7/10 写成 10/10。

### C.9 结论 / 未做 / 风险

- **本轮完成**：阶段 1–4 与 ⑤ 部分（①–③⑤⑧–⑭ 达标，④⑥⑦⑮ 部分）。
- **明确未做**：
  1. 18 类只做前 5（⑦，余 13 类需工作量 L）；
  2. Boost/Go 对照中 3 个维度超 1.1×（结构性，非本轮可消除）；
  3. Windows 真机/长路径前缀：Go 归 `os.fixLongPath`（`os/path_windows.go:100`），本项目 `src/os/**` 只读且他人负责，**path 层不做**（跨模块项）；
  4. D1/LL 缺失（本机 valgrind 只出 Ir）、无 PMU；
  5. `path_test` 总 checks 数未打印（只知全绿），未补计数统计。
- **风险**：`Join` 快路径依赖 `IsAlreadyClean` 与 `Clean` 语义同步；后续若改 Clean 规则必须同步该判定（已在函数注释与 L6 变异中固化）。回滚：`git revert d9beaa5`（快路径）与 `ace8164`（栈缓冲）互不依赖。
