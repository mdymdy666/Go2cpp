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

## 六、扩展版（约 420 字，直接填表用）

**核心功能**：用 C++ 复刻 Go 的并发运行时语义，提供 GMP 调度、libc IO 拦截、网络/存储/隧道/调试一体化基座。业务代码保持同步写法，运行时把阻塞 IO 自动转成 Fiber 挂起与唤醒；已在 4.2 万行的抖音应用（短视频、直播、弹幕、评论、私信、搜索）落地，主服务已跑在该运行时上。

**创新点**：
1. **同步写法、异步执行**：libc 层拦截 read/write/connect/accept，按「能否归约为 fd 就绪」判定 park 或直调；socket/FIFO 走 epoll + Fiber park，普通文件直调，醒不来的调用走 BlockingRegion + sysmon 补 M，业务零改造。
2. **GMP 三级调度**：G/P/M 分离 + work stealing + sysmon 阻塞监控与替代 M；实测 100 并发仅 13 线程，慢 DB 注入下 healthz 仍 1.3ms。
3. **原语与运行时一致**：自研 sync::Mutex/ConditionVariable/Future（等待时 park Fiber）；全项目审计出 69 处并发隐患并修复 A 类 52 处（含 G 内持锁跑 handler、连接池 cv.wait、日志锁内 flush 等真实死锁）。
4. **运行时可观测**：内置 DebugServer + 6 个 MCP 探针（/debug/scheduler|fibers|sync|resources|events|dump），实时查看 P/M、runqueue、任务数与阻塞计数；据此定位并修复 GMP 内存泄漏（fresh 连接 RSS 增幅 424MB→20.9MB、VmSize 32.4GB→1.08GB）。
5. **全栈基座**：HTTP/SSE/WebSocket、SQLite/KV/队列/ORM、反向隧道/中继、配置/日志/指标一体，业务只写 handler。

**应用验证**：抖音 30min soak P99 2.7–3.8ms、0 个 5xx；主服务切换 GMP 后稳定运行。

## 七、完整版（约 650 字，适合单独材料）

**一、项目定位**：Go2Cpp 是 C++ 上的 Go 式并发运行时基座——把 Go 运行时最核心的三件事（GMP 调度、同步写法异步执行、运行时自观测）用 C++ 复刻，让 C++ 业务代码获得与 Go 同级的并发表达能力。

**二、核心功能**：
1. GMP 调度器：G（Fiber）/P（处理器本地队列）/M（OS 线程）三级调度，work stealing 负载均衡，sysmon 监控阻塞/长调用/抢占，阻塞区自动申请替代 M。
2. libc IO 拦截：read/write/recv/send/connect/accept/poll/sleep 等入口 interposition，按「能否归约为某个 fd 就绪」三路处置（park Fiber / BlockingRegion+补 M / 直调），业务零改造。
3. 同步原语：Mutex/ConditionVariable/Future/Promise，等待者 park 而非阻塞线程，与调度器共享等待队列。
4. 网络/存储/隧道：HTTP/SSE/WebSocket（bento）、SQLite/KV/队列/ORM/watch（storage）、反向隧道与中继（tunnel/relay）。
5. 运行时探针：DebugServer + MCP 6 工具（scheduler/fibers/sync/resources/events/dump），可查 P/M、runqueue、任务数、park/阻塞计数。

**三、创新点**：
1. 同步写法、异步执行：不改业务代码，靠 IO 拦截把阻塞调用变成 Fiber park/wake——业务侧没有任何 co_await、回调或状态机。
2. GMP + 阻塞区补位：慢 IO（DB/磁盘）时 sysmon 申请替代 M，避免线程池被慢连接钉死；实测 100 并发 13 线程、慢 DB 下 healthz 1.3ms。
3. 并发原语强制统一：审计全项目 2929 处 std 并发原语，区分 A（G 内持锁可能 park）/B/C，修复 A 类 52 处——含「G 内持锁跑整个 handler」「连接池 cv.wait 挂死 M」「日志锁内 flush 触发 hook park」等真实死锁。
4. 运行时可观测、问题可量化：6 个 MCP 探针让并发问题可测量；据此定位并修复 GMP 内存泄漏（RSS +424MB→+20.9MB、VmSize +32.4GB→+1.08GB、M 创建 9177→217）。
5. 全栈复用：业务应用只写 handler，网络/存储/隧道/调试全部复用基座。

**四、应用验证（抖音）**：规模 4.2 万行（C++ 14700 / Python 20604 / 前端 6369 / 其他 370），覆盖短视频 feed、详情/评论/点赞/收藏、发布上传、搜索、私信、通知、直播（WHIP 推流 + HLS 播放 + 弹幕 + 举报）、多标签账号隔离；2026-12-03 18:23 主服务正式切到 GMP 运行时；30min soak P99 2.7–3.8ms、0 个 5xx。

**边界（不写进表）**：hook 仅 Linux（Windows 走 bento 回退）；只复刻并发运行时，不实现 Go 语言前端（无转译层）。
