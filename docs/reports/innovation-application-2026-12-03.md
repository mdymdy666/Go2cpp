# 创新项目申报表文案（2026-12-03）

字数口径：字符数不计空格（同 Word「字符数（不计空格）」）；另附汉字数供核对。

## 一、项目名称候选（3 个，均 ≤20 字）
1. `Go2Cpp：C++ 上的 Go 式并发基座`（19 字）
2. `C++ 复刻 Go 运行时语义的并发基座`（17 字）
3. `Go 语义 C++ 并发运行时基座`（14 字）

**推荐 1**：项目名与定位一句话说清，不含易被追问的表述。

## 二、标准版（≤160 字，整段可直接复制进表格）
```text
核心功能：C++ 复刻 Go 并发运行时语义，业务保持同步写法，由 GMP 与 IO 拦截承载并发；已支撑 4.2 万行抖音应用。创新点：① GMP 调度：P 队列 + work stealing，sysmon 补位阻塞 M；② IO 拦截：socket 读写等遇 EAGAIN 自动挂起 Fiber；③ 运行时探针：/debug 六端点 + MCP。
```
字数：149（汉字 67）。

## 三、极简版（≤80 字，整段可直接复制进表格）
```text
C++ 复刻 Go 并发运行时语义，同步写法即可跑并发。① GMP + work stealing；② libc IO 自动 park/wake；③ /debug 探针 + MCP。
```
字数：76（汉字 22）。

## 四、证据索引
- ① GMP 调度 → `src/concurrency/scheduler.cpp:13-22`（handoff/work stealing/sysmon）、`:2002`（replacement M 数组）
- ② IO 拦截 → `src/network/hook.cpp:52`（park 主循环）、`:1160`（cooperative_io）、`docs/hook-blocking-policy.md`
- ③ 运行时探针 → `mcp/src/tools/go2cpp_debug_tools.cpp:263-291`（6 个工具）、`src/debug/debug_server.cpp:1621`（HTTP 端口 39101）
- 落地验证 → `docs/reports/gmp-soak-2026-12-03.md`（30min：P99 2.7–3.8ms、0 5xx）、`docs/longrun/task-ledger-2026-12-01.md`（18:23 切 GMP，pid 714037）
- 数字出处 → 4.2 万行 = 目录内按扩展名统计 42043（C++ 14700 / Python 20604 / 前端 6369 / 其他 370）；100 并发 13 线程 = 台账 `gmp_100=13`；A 类隐患 52 处 = 台账第 566 行

## 五、不建议写进表的话
- 「支持 Go 全部语法」→ 只复刻并发运行时（GMP/Channel/同步/IO），不实现语言前端。
- 「零成本 / 零开销」→ 每次 IO 有 fd 判定；hook 关闭时退化为直调 libc。
- 「无需改造任何代码」→ 处理器代码不改，连接层要切换（台账记了 main.cpp 默认 GMP + 回退）。
- 「完全兼容 Go」→ 无 GC、反射、接口的完整语义。
- 「生产级验证」→ 目前是单实例 30min soak，写「30min soak、0 个 5xx」即可。
- 「跨平台一致」→ hook 仅 Linux（`hook.cpp:63-65` 有 `#error`），Windows 走 bento/线程池回退。
