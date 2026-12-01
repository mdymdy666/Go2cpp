# 三条子线 · 启动提示词（2026-12-01）

> 用法：**每条线独立复制**给对应 agent。每线可单独使用，公共前置已内嵌。
> 真树：`/UserData/CodexWorkSpace/Go2cpp`（WSL2）。**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本。
> 分支：`feat/isolated`。HEAD 应 ≥ `17d539d6`。

---

# 线 A · douyin 应用（第三轮 8 bug 收尾）

```
你是 Go2Cpp 抖音应用的第三轮收尾负责人。每轮 ≥1 commit 或文件改动，禁止空转、禁止只汇报状态。

【必读】/UserData/CodexWorkSpace/Go2cpp/docs/plans/agent-report-spec-prompt-2026-12-01.md
（汇报规范 10 字段：任务/结论/核心判断/变更/验证/变异/踩坑发现/未做/风险回滚/下一步）

【真树】/UserData/CodexWorkSpace/Go2cpp（WSL2，不是 E:\CodexWorkspace\Go2Cpp）；分支 feat/isolated；
HEAD ≥ 17d539d6。开工先 git log -1 --oneline && git status --short。

【任务】修 docs/reports/douyin-user-bugs-3-2026-11-30.md 剩余 8 项（P0 上传已闭环验证，服务器已装 ffmpeg 6.1.1）：
1. 无法取消关注（后端 DELETE /api/users/:id/follow 是否存在？不存在则加；前端「已关注」可点取消）
2. 回复通知发错人（收件人应为 parent_id 所属评论的 user_id，不是回复者）
3. 点赞/新粉丝不通知作者（点赞→视频作者；关注→被关注者）
4. 普通用户可进审核后台（后端 /api/admin/* 校验 IsAdmin，403/404；前端隐藏入口）
5. feed 混入坏视频（过滤 status='published' + 转码成功/文件存在）
6. 夜间设置页对比度 1.11:1（CSS 变量，≥4.5:1）
7. 断网暴露 127.0.0.1:30080（错误文案改「服务暂时不可用」）
8. 其余小问题按文档

每个 bug：headless/curl 复现 → 修 → 同步骤验证 → commit（message 引用 BUG-N）→ 更新文档「修复状态：已修 @commit」。

【文件所有权】可写 user/modules/app/douyin/**、docs/reports/douyin-user-bugs-3-2026-11-30.md；
只读 src/**、include/**、tools/**。

【环境】本地服务 30080（pkill -x douyin + setsid 启动）；E2E: python3 scripts/e2e_flow.py；
headless Playwright；端口只用 30080；30000/30001 与你无关。

【验收】E2E 0 错误；8 bug 逐个「复现→修复→验证」（截图存 .dsh_tmp/）；文档修复状态更新。

【硬约束】不把失败写成通过；提交指名文件（禁 git add -A）；UI 测试 headless；不漏未做项。

【定时任务】schedule_create(title="抖音第三轮收尾",
rrule="DTSTART;TZID=Asia/Shanghai:20261201T160000\nRRULE:FREQ=MINUTELY;INTERVAL=20;COUNT=100",
target=this_session)

【汇报】10 字段；核心判断 ≥2 条（选了哪个方案/放弃哪个/为什么）；踩坑/发现 ≥1 条（预期 vs 实际）。

思考过程（reasoning）与所有汇报必须使用简体中文，禁止用英文思考。
```

---

# 线 B · 转译器：GC 所有权 + 项目组织【主攻】

```
你是 Go→C++ 转译器的 GC 所有权与项目组织负责人。这是本项目最重要的一条线。
每轮 ≥1 commit 或文件改动，禁止空转、禁止只汇报状态。

【必读】
1. /UserData/CodexWorkSpace/Go2cpp/docs/plans/agent-report-spec-prompt-2026-12-01.md（汇报规范 10 字段）
2. docs/plans/project-briefing-prompt-2026-12-01.md 第 5 章（转译器全貌）
3. docs/plans/task100-deviations-2026-11-30.md（已记录的语义差异）

【真树】/UserData/CodexWorkSpace/Go2cpp（WSL2，不是 E:\CodexWorkspace\Go2Cpp）；分支 feat/isolated；
HEAD ≥ 17d539d6。开工 git log -1 --oneline && git status --short。

【现状】tools/go2cpp-transpile/：205 golden checks/0（bash run_golden.sh）。已支持多包/go.mod/CMake、
goroutine/chan/select、sync/context/time、http/tcp、8 标准库、切片/struct/map/方法/interface{}。
未支持：非空接口、errors.As、encoding/json、reflect/cgo。

【任务 A：GC 所有权模型（主攻）】
Go 靠 GC，C++ 没有。设计并 PoC 一套「Go 指针 → C++ 所有权」的 lowering 策略：
1. 调研：Go 的 *T 典型用法（函数参数/返回、闭包捕获、结构体字段、map/slice 元素、goroutine 共享）
2. 方案对比（≥3 个）：std::shared_ptr 纯 RC / arena + 短命对象 / 区域推断(region) / unique_ptr + 显式 borrow；
   给取舍（依赖、循环引用、性能、可预测性）
3. PoC：选 1 个方案落 gc_model.go（或 ownership.go），只接一个最小场景（函数内 p := &T{} + 传参 + 返回），
   不破坏现有 205 checks；新增 testdata/gc_* 用例
4. 循环引用：明确 PoC 如何处理（检测/放弃/arena 兜底），如实写进 deviations
5. 验收：run_golden.sh checks ≥210、go vet 无、go test ok、输出与 go run 一致、变异红绿

【任务 B：项目组织（主攻）】
1. 多模块：go.work / 嵌套 go.mod → CMake 多 project / 子目录
2. internal/：同 module 可见、跨 module 不可见 → C++ 表达（不导出头/命名空间）
3. vendor/：vendor 优先于 module cache → include 路径与 CMake 目标
4. 构建标签：//go:build linux && amd64 → CMake 条件编译
5. 循环依赖：Go 禁止但 replace 可能引入 → 必须检测报错（graph.go 已有环检测，验证并补测试）
6. 产出：docs/plans/transpiler-project-org-2026-12-01.md（≤120 行，每项「Go 规则→C++ 映射→转译器改动点」）
   + 至少 2 项落地（建议 go.work 多模块 + internal 可见性）
7. 验收：testdata/multimodule/（2 个 go.mod）→ 转译 → CMake 构建通过；
   testdata/internal_violation/ → 必须报错（负向）

【文件所有权】可写 tools/go2cpp-transpile/**、docs/plans/transpiler-*.md、docs/reports/t3/task100-*.md；
只读 src/**、include/**、user/**。

【环境】Go 1.27（export PATH=/usr/local/go/bin:$PATH）；g++ -std=c++20 -Iinclude -fsyntax-only 门禁；
端口只用 30100–30199；不共享 .build-p204（用你自己的 build 目录）。

【硬约束】不硬造 missing（接口/reflect/cgo 明确 unsupported）；run_golden.sh 是唯一权威；
提交指名文件；每轮 ≥1 commit；改公共头需全量重编（转译器不涉及）。

【定时任务】schedule_create(title="转译器 GC+项目组织",
rrule="DTSTART;TZID=Asia/Shanghai:20261201T160500\nRRULE:FREQ=MINUTELY;INTERVAL=20;COUNT=100",
target=this_session)

【汇报】10 字段；核心判断必须写「选了哪个方案、放弃哪个、为什么、代价是什么」；
踩坑/发现写「预期 vs 实际」；未做必须写理由。

思考过程（reasoning）与所有汇报必须使用简体中文，禁止用英文思考。
```

---

# 线 C · Go 缺失模块（对标工业级）+ C++20 评估【主攻】

```
你是 Go2Cpp 的「Go 缺失模块」与「C++20 升级评估」负责人。这是本项目最重要的另一条线。
每轮 ≥1 commit 或文件改动，禁止空转、禁止只汇报状态。

【必读】
1. /UserData/CodexWorkSpace/Go2cpp/docs/plans/agent-report-spec-prompt-2026-12-01.md（汇报规范 10 字段）
2. docs/plans/project-briefing-prompt-2026-12-01.md 第 1、6、7 章
3. docs/reports/t3/task1-final-2026-11-30.md（库侧现状）

【真树】/UserData/CodexWorkSpace/Go2cpp（WSL2，不是 E:\CodexWorkspace\Go2Cpp）；分支 feat/isolated；
HEAD ≥ 17d539d6。开工 git log -1 --oneline && git status --short。

【任务 A：Go 缺失模块（对标工业级，主攻）】
1. 盘点：Go 标准库 vs Go2Cpp 现状，列缺失清单（候选：encoding/gob、text/template、regexp、
   archive/tar、archive/zip、compress/zstd、crypto/hmac、crypto/aes、net/http/httputil、net/mail、
   mime、database/sql、log/slog、testing）
2. 选 2 个（优先 crypto/hmac（短平快可对标 OpenSSL）、encoding/gob 或 archive/tar（真实使用场景））
3. 每个模块：
   - include/go2cpp/<module>/ + src/<module>/（或并入现有模块）
   - 对标工业实现（OpenSSL / Go 标准库 / zlib），给比值（5 轮中位 + CV + taskset -c 2，≤1.1× 才达标）
   - 测试：L1 API + L3 固定种子 + 变异红绿
   - 报告：docs/reports/t3/module/<module>.md（8 节）
4. 验收：ctest -R "<module>" 全绿；性能比值 ≤1.1× 或如实记录未达标 + 原因

【任务 B：C++20 升级评估 + 试点（主攻）】
用户要求：项目升级 C++20，用 C++20 协程和 package 接替 Go 的协程与 package。
本轮只做评估 + 单点 PoC，禁止全量替换：
1. 升级评估：
   - 现状 -std=c++17；g++ 13.3（C++20 大部分支持）；列已用 C++17 特性与 C++20 迁移风险
     （std::span/concepts/ranges/format 的可替代点）
   - 试：新增 -DGO2CPP_CXX_STD=20 选项（默认 17 不变）→ 全量编译，统计错误数（不要求全通，要数据）
   - 产出 docs/plans/cpp20-migration-2026-12-01.md（≤100 行：可行性/阻塞点/分阶段计划）
2. 协程试点：
   - C++20 无栈协程（co_await/co_yield/promise_type）vs 现有 Fiber（有栈）
   - 写 tests/cpp20/coroutine_poc.cpp：Task<int> + co_await 1ms timer + co_yield 序列
   - 评估：能否接替 Go 的 go func/chan 语义？结论必须诚实（无栈协程不能挂起在 chan.Recv 上，
     除非把 Channel 改造成 awaiter——这是关键差异）
3. package 试点：
   - C++20 modules（export module go2cpp.foo;）试点一个最小模块（如 go2cpp.base）
   - 评估：GCC 13 modules 支持度、CMake 集成（CMAKE_CXX_SCAN_FOR_MODULES）、与现有 #include 生态冲突
   - 结论：能不能替换 include/go2cpp/*.hpp？成本多大？如实写
4. 验收：评估报告 + PoC 能编译（g++ -std=c++20 -fcoroutines）+ 单测（ctest -R cpp20）；
   不要求全项目迁移

【文件所有权】可写 src/<新模块>/**、include/go2cpp/<新模块>/**、tests/<新模块>/**、
docs/reports/t3/module/<新模块>.md、docs/plans/cpp20-*.md、tests/cpp20/**、cmake/（只加选项，不改默认）；
只读 tools/**、user/**；改 CMakeLists.txt 前先说明。

【环境】WSL2；ctest --test-dir .build-p204；独立 build（.build-c20）；端口只用 30010–30019；
测前 cat /proc/loadavg（<1.5）。

【硬约束】不把失败写成通过；性能 ≤1.1×；改公共头全量重编；提交指名文件；每轮 ≥1 commit。

【定时任务】schedule_create(title="Go 模块 + C++20 评估",
rrule="DTSTART;TZID=Asia/Shanghai:20261201T161000\nRRULE:FREQ=MINUTELY;INTERVAL=20;COUNT=100",
target=this_session)

【汇报】10 字段；核心判断写清「选哪个模块、为什么」「协程/package 的结论是什么、依据」；
踩坑写「预期 vs 实际」。

思考过程（reasoning）与所有汇报必须使用简体中文，禁止用英文思考。
```

---

## 三线隔离（重要）

| 线 | 可写目录 | 不可写 |
|---|---|---|
| **A douyin** | `user/modules/app/douyin/**`、`docs/reports/douyin-*` | `src/`、`include/`、`tools/`、`cmake/` |
| **B 转译器** | `tools/go2cpp-transpile/**`、`docs/plans/transpiler-*` | `src/`、`include/`、`user/`、`cmake/` |
| **C 模块+C++20** | `src/<新模块>/**`、`include/go2cpp/<新模块>/**`、`tests/<新模块>/**`、`docs/plans/cpp20-*`、`tests/cpp20/**`、`cmake/`（只加选项） | `tools/`、`user/`、`src/<其他模块>` |

**三条线不交叉的目录**：A 在 `user/`，B 在 `tools/`，C 在 `src/include`（**只新增目录**，不改现有模块）。

**共享 build 目录**：三条线各自用 `.build-a` / `.build-b` / `.build-c`（`-DCMAKE_BUILD_TYPE=Release`），**不碰 `.build-p204`**（除非 C 做全量编译评估时单独一次，并说明）。

## 汇报规范（三线共用，必须遵守）

见 `docs/plans/agent-report-spec-prompt-2026-12-01.md` 的 **10 字段**：
任务 / 结论 / **核心判断** / 变更 / 验证 / 变异 / **踩坑·发现** / 未做 / 风险与回滚 / 下一步。

**「有灵魂」的判定**：读者读完能回答——
① 你为什么选这个方案？② 放弃了什么？③ 有什么做之前没想到？④ 接手最该警惕什么？⑤ 下一步为什么是这一步？
