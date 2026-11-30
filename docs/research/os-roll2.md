# os 二次滚动（阶段③，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `f27202d`（② 提交后），分支 feat/isolated。
- 目的：把 ② 的判定逐条回代码复核（不靠印象），锁定 ④ 的开发顺序、接口语义与验收；不改源码。
- 方法：`sed`/`grep` 读 `src/os/**`、`tests/os/**`、`docs/reports/asm-os.md`；构建配置见 §4（独立 `.build-os9`）。

## 1. 复核结果（8 条，含 3 处改判）

| # | ② 原判定 | 复核结论 | 证据 | 处理 |
|---|---|---|---|---|
| 1 | ⑤ objdump 🟡 | **改判 ❌** | `docs/reports/asm-os.md` mtime **11-07 23:16**，全文仅 **4 处** `objdump` 关键词，无本 HEAD 前后对比 | ⑤ 重新出 `docs/reports/t3/asm-os.md` |
| 2 | ⑧ L1 🟡 | **维持 🟡（待复跑）** | `os.md` 的 `checks=134` 是 11-18 旧 HEAD；`.build-p204` 是父 agent，不共用 | ⑤ 在 `.build-os9` 重跑 `go2cpp_os_test` 回填 |
| 3 | ⑩ L3 10 万 ✅ | **确认 ✅** | `test_os_file.cpp:1152 ScenarioRandomFileOps100k`，`:1154 std::mt19937_64 rng(0x20261128b0ULL)` | 保持 |
| 4 | ⑬ L6 变异 🟡 | **确认 🟡** | `os.md` 两次变异（`ReadAt` 关闭检查、超长路径 5000→10）均非本 HEAD；本轮 ④ 必须对 `StatMany` 重做 | ④ 内做「改坏→红→还原绿」 |
| 5 | ④ 扩展点 ✅ | **确认 ✅** | 进程后端 2 处（`proc.hpp:553/574` + `Go2CppModules.cmake:325-329`）；通道注册表 1–2 处（`channel.hpp:566/572/578`） | 不加新扩展点 |
| 6 | ② 所有权 🟡 | **维持 🟡** | RAII/幂等 `Close` 齐全（`shm.cpp:100-104`、`pty.hpp:156-160`），但无成表；`Process`「谁持有谁 Wait」（`proc.hpp:602`）仅是注释 | ⑤ 补 8 行所有权表 |
| 7 | ⑮ 无库对照 ❌ | **确认 ❌** | `grep -in "libuv\|boost.process" docs/reports/t3/module/os.md docs/reports/asm-os.md` → **0 命中** | ⑤ 建同机探针 + 源码语义 5 维 |
| 8 | ⑦ 18 类 ❌ | **确认 ❌** | `grep -rn "18 类" docs/` 在 os 范围 0 命中；现有只有 API 覆盖矩阵（`os.md` §5） | ⑤ 补前 5 类 + 物理下限 |

## 2. ④ 开发项决策（一项一 commit）

**选择：`StatManyInDir` + `StatMany`（文件系统批量 stat）。理由**：
- 三库（libuv `uv_fs_stat`、Boost.Process、Rust `std::fs`）都**没有**批量 stat API；libuv 靠线程池发多次 request，
  即「批量」在工业界是**调用方的事**。`os` 补这一层是真实架构缺口，不是抄 API。
- 与 ① 的结论一致（`os-industry.md` §4）：信号表/posix_spawn 成本更高，先做 stat。
- 可单测、可变异、可与 libuv `uv_fs_stat` 循环做 5 维对照。

**接口语义（写入 `dir.hpp`）**：

```cpp
struct StatBatchEntry final {
    std::string name;              // 输入名原样回传
    FileStatus status;             // 逐项错误，不因前项失败中断
    struct ::stat info{};          // status.ok() 时有效
};
// 一次 open(dir) + N 次 fstatat(dirfd, name)；name 禁止 '/'、空、"."、".."
FileStatus StatManyInDir(const std::string& dir, const std::vector<std::string>& names,
                         std::vector<StatBatchEntry>* out, bool follow_symlink = true,
                         std::string* error = nullptr);

// 独立路径批量（内部逐条 StatPath，错误隔离、顺序保持）
struct StatBatchResult final {
    std::string path;
    FileStatus status;
    struct ::stat info{};
};
FileStatus StatMany(const std::vector<std::string>& paths,
                    std::vector<StatBatchResult>* out, bool follow_symlink = true,
                    std::string* error = nullptr);
```

**关键语义（必须测试）**：
1. **错误隔离**：第 2 项 ENOENT 不影响第 3 项成功；`out->size() == names.size()`；整体 `FileStatus` 只反映「批量容器可执行」
   （目录打不开/参数非法才整体失败）。
2. **逃逸防护**：`name` 含 `/`、为空、`.`、`..` → 该项 `kInvalidArgument`，不触碰目录外路径。
3. **符号链接**：`follow_symlink=false` 用 `AT_SYMLINK_NOFOLLOW`，返回链接自身 `st_size`；`true` 返回目标。
4. **零多余拷贝**：目录只 `open` 一次；`out` 预留 `names.size()`，循环内不 realloc。

## 3. ④ 验收与变异

- 验收：`cmake --build .build-os9 --target go2cpp_os_test -j`；`./.build-os9/go2cpp_os_test` → 新增 `[os][statmany]` 段
  `checks>=40 failures=0`，末行 `[os] failures=0`。
- 变异：把 `StatManyInDir` 的 `AT_SYMLINK_NOFOLLOW` 去掉（follow=false 时也跟随）→ 链接项 `st_size` 断言红；
  还原后绿。记录命令与输出摘要。
- **不夸大**：批量 stat 仍是 N 次 `fstatat`，只省「N 次目录路径解析 + N 次 open」，**不是一次 syscall 查 N 项**；
  报告按此口径写。

## 4. 环境与构建

- 独立 `.build-os9`（Release、`GO2CPP_BUILD_TESTS=ON`、`GO2CPP_WITH_BENTO=ON`），**不用** `.build-p204`。
- 只编 `go2cpp_os_test`，不跑全量 ctest（时间预算）；`cat /proc/loadavg` 记录在报告。
- 临时文件写 `E:\CodexWorkspace\Go2Cpp\.dsh_tmp\`，用完删；0 残留进程。

## 5. 风险

- `dir.hpp`/`dir.cpp` 是 os 自有文件，无跨模块冲突；`tests/os/test_os_file.cpp` 只加场景，不改现有断言。
- `structure stat` 跨平台：`dir.cpp` 已有 `#if defined(_WIN32)` 桩，新 API 同样要 Windows 桩（返回 `kUnsupported`），
  否则 Windows 编译断。已列入 ④ 实现清单。
