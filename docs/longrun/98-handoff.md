# Go2Cpp 项目交接文档（98-handoff，详版）

> **给接手的 agent**：本文件共 **8 个方面、96 个引导点**，**每个点不少于 100 字详细说明**，覆盖架构、模块状态、douyin 应用、demo 套件、验证基线、运行部署、已知坑、回复格式。
> 所有数字都可在仓库里用给出的命令复算；所有「事实」都带 `file:line` 或命令；所有「坑」都是真实踩过的，不是假设。
> 建议读法：先读第 0 节（怎么用）→ 第 1 节（总览）→ 按需跳读 2–8 节。每读一节，用给出的命令在终端跑一遍，比只读文字有效。

---

## 0. 怎么用这份文档（6 点）

### 0.1 真树路径：只认 `/UserData/CodexWorkSpace/Go2cpp`
这是 WSL2 里的唯一真树，`git`、`src/`、`include/`、`docs/`、`demo/` 都在这里。Windows 侧还有一个 `E:\CodexWorkspace\Go2Cpp`，那是**过期的旧副本**（只有 `log/`、`.dsh_tmp/`，**没有 `src/`**），曾经两次害得子 agent「编译全失败、找不到源码」。所以派任何子 agent 时，prompt 里必须写绝对路径 `/UserData/CodexWorkSpace/Go2cpp`，并加一句「**不是 E:\CodexWorkspace\Go2Cpp（旧副本）**」。你自己开工第一步也先 `pwd` + `ls src/` 双重确认，别信 prompt 里的路径。

### 0.2 开工三步：`git log -1 --oneline && git status --short && ls src/ include/`
这三步能立刻暴露三类问题：① HEAD 是不是你以为的那个 commit（交接后别人可能已经提交过）；② 工作区有没有未提交的半成品（**绝不能**在别人的未提交改动上继续改）；③ `src/` 和 `include/` 是否存在（判断有没有走错路径）。如果 `git status` 显示 `?? demo/` 或 `modified: user/.../douyin.db`，先弄清是谁的改动再动手——`douyin.db` 是运行时数据，**永远不该提交**。

### 0.3 分支与远端：`feat/isolated`，两个远端各有用途
主分支是 `feat/isolated`（与 `main` 同 HEAD）。两个远端：**GitHub** `https://github.com/mdymdy666/Go2cpp.git`（日常开发，推送走 Windows 侧脚本）；**课程仓库** `https://git.wpsit.cn/hzau-2028-cpp-tasks/mingdongyang`（`master` 分支，交付用，落点 `ClassExamProject/go2cpp/`）。注意：WSL 里 `git push` 会因为 DNS 解析到 `::1` 而失败，**推送必须在 Windows 侧**用 `python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py` 执行；WSL 只做 `add/commit/log/diff` 等本地操作。

### 0.4 构建目录：`.build-gmp` 是唯一主构建，并行 agent 必须用独立目录
`.build-gmp` 是当前唯一的 Release 构建目录，douyin、6 个 demo、`gmp_demo` 的产物都在里面。**它很脆弱**：多个 agent 同时 `cmake -S . -B .build-gmp` 重新 configure，曾把 `douyin` 主 target 的二进制清掉，导致生产 502、`restart_stack.sh` 报 `STACK FAIL`。所以并行 agent 必须用 `.build-<name>` 独立目录，**只有父 agent 能在 `.build-gmp` 上构建**；demo agent 也用独立目录（H75 就是 `demo/06-network-storage/CMakeLists.txt` 支持独立 configure）。

### 0.5 本文档不替代流水台账与阶段快照
`docs/longrun/task-ledger-2026-12-01.md` 是流水台账（约 2000 行），按时间记录了每一轮做了什么、验收数字、踩的坑、commit hash；`docs/longrun/PROGRESS-*.md` 是阶段快照（如 `PROGRESS-2026-12-04-2.md`）。本文档是**索引 + 状态汇总**，不重复台账的流水；遇到「这件事为什么变成这样」，去台账搜关键词（如 `SQLITE_CORRUPT`、`STACK FAIL`、`H62`）。

### 0.6 读的顺序：本文 → 台账最后 200 行 → `demo/README.md` → `docs/modules/*.md`
推荐的顺序是：先读本文建立全局；再读台账最后 200 行（了解最近的决策与教训）；再看 `demo/README.md`（6 个 demo 的编译/启动/验收命令，最实用）；最后按需读 `docs/modules/*.md`（每个模块的详细设计）。**不要一上来读 `src/` 源码**——216k 行会淹死人；先跑 `demo/` 和 `verify` 脚本，从行为反推实现。

---

## 1. 项目总览（10 点）

### 1.1 项目是什么：C++ 实现的「Go 运行时能力」基座
Go2Cpp 用 C++17 复刻了 Go 运行时的核心能力，让「同步写法、异步执行」在 C++ 里可用：**GMP 调度器**（G=Fiber、P=Processor、M=stdlib 线程）+ **libc hook**（把 `read/write/sleep/connect` 等阻塞调用 hook 成 fiber 让出）+ **bento 事件驱动网络**（跨平台 epoll/IOCP）+ **存储**（SQLite/KV/LevelDB 封装）+ **网络栈**（HTTP/1.1/HTTP2/HTTP3/io_uring）+ **自研 WebRTC**（RTP/RTCP/SRTP/RTX/NACK/TWCC）+ **隧道**（反向隧道/TLS/Schannel）+ **MCP 框架**（C++ 实现 MCP 协议）。这些能力各自独立可测，也被 douyin 这个真实应用串起来用。

### 1.2 规模：`src/` 216k 行、`tests/` 372k 行、总 128 万行
精确统计（`find src -name '*.cpp' -o -name '*.hpp' | xargs wc -l`）：`src/` **216,050 行 / 289 文件**（32 个模块）；`include/` **159,272 行 / 478 文件**（公开头）；`tests/` **372,436 行 / 678 文件**（测试比实现还多）；`mcp/` **18,023 行 / 87 文件**；`user/` **37,324 行 / 159 文件**（含 douyin 16,560 行）；`demo/` **31,043 行**（6 个套件）；`tools/` 32,267 行；`examples/` 11,647 行；全项目 **2,702 代码文件 / 1,282,106 行**。

### 1.3 git：2,554 commits、5,352 tracked files
`git rev-list --count HEAD` = **2,554**；`git ls-files | wc -l` = **5,352**。这个仓库历史很长，有很多 `.build-*` 的残留目录（几百个）——它们是**未跟踪**的构建产物，不要提交、也不要删（有些可能还有用）。`git status` 里看到 `data/douyin.db` 被修改是常态（运行时写入），**永远不要 `git add` 它**；`static/screenshots/` 下的 png 是测试产物，也不该提交。

### 1.4 构建：CMake + Ninja，C++17 默认，C++20 有 CI 矩阵
主构建用 CMake + Ninja，默认 C++17（`CMAKE_CXX_STANDARD=17`），C++20 通过 `GO2CPP_CXX_STANDARD=20` 可选，CI 有 `c++17`/`c++20` 双矩阵。关键 CMake 开关：`GO2CPP_BUILD_TESTS`（默认 ON）、`GO2CPP_BUILD_DEMOS`（默认 ON，注册 6 个 demo）、`GO2CPP_WITH_MCP`（默认 OFF，启用后产生 `mcp_core` 库）、`GO2CPP_WITH_BENTO`。构建命令：`cmake -S . -B .build-gmp -DCMAKE_BUILD_TYPE=Release && cmake --build .build-gmp -j8`。

### 1.5 入口：`include/go2cpp/` 是公开头，`src/` 是 32 个模块实现
`include/go2cpp/` 下有 39 个子目录（`app`/`bento`/`bufio`/`cache`/`compress`/`concurrency`/`config`/`container`/`core`/`debug`/`detail`/`distributed`/`encoding`/`error`/`frame`/`go`/`hash`/`json`/`log`/`logging`/`math`/`media`/`metrics`/`net`/`network`/`os`/`p2p`/`path`/`platform`/`rd_net`/`reflect`/`relay`/`resilience`/`rpc`/`scheduler`/`storage`/`tools`/`tunnel`），对应 `src/` 下的实现。**读代码从 `include/` 的头文件开始**——头文件里的类声明比 `.cpp` 更容易建立概念模型；`src/` 里的 `.cpp` 只在需要看实现细节时读。

### 1.6 应用：douyin（抖音演示）与 bilibili（B 站演示）
`user/modules/app/douyin/` 是主要的演示应用（16,560 行 C++ + 289KB 前端 JS），实现了短视频的完整闭环：feed、详情、评论（含二级回复/举报）、弹幕、点赞、收藏、合集、观看历史、搜索、消息、发布、后台管理、直播（对接 MediaMTX）。`user/modules/app/bilibili/` 是另一个演示应用（B 站风格），规模较小。两个应用都跑在 go2cpp 的 HTTP server + GMP 调度上。

### 1.7 测试：678 个测试源，ctest 可全跑
`tests/` 下 678 个测试文件、37 万行，覆盖每个模块的 API。跑法：`ctest --test-dir .build-gmp --output-on-failure`（Linux/WSL2 全绿）；Windows MSVC 有单独的验证轮（`docs/longrun/` 里有记录）。测试风格是「断言 + checks 计数」，输出 `checks=N failures=0` 格式——**新写的测试也遵循这个格式**，便于统一解析。

### 1.8 文档：`docs/` 1,070 篇，模块文档在 `docs/modules/*.md`
`docs/` 下有 1,070 个文件，分几类：`docs/modules/*.md`（每个模块的设计文档，如 `webrtc-media.md`、`mcp.md`）、`docs/reports/`（阶段验收报告）、`docs/longrun/`（台账/进度/交接）、`docs/demos/`（demo 的 README 与视频说明）。**写新功能前先看对应模块文档**——多数设计决策已经写在里面，能省很多试错。

### 1.9 演示：`demo/` 6 个套件 + `examples/gmp_demo` 指标源
`demo/` 是 6 个独立可跑的演示套件（30301–30306），每个 ≥4,500 行 C++ + 暗色 Web UI + 保姆级 README；`examples/gmp_demo/main.cpp`（628 行）是独立的 GMP 指标源，跑在 30200（业务）/30201（debug），**demo 01/02/06 都读它的 `/debug/scheduler`**。演示时先起 `gmp_demo`，再起各个 demo，否则 `gmp_status` 会返回结构化错误。

### 1.10 当前状态：6 demo 全验收、douyin 公网已关、交付包已出
截至 2026-12-05：6 个 demo 全部验收（**31,043 行 / 425 项检查 / 6/6 公网 200**）；6 段演示视频已交付（1920×1080/25fps/≥24s，`docs/demos/demo-videos/`）；douyin 公网服务**已按用户要求关闭**（30080/30081/8888/8889/1935/30003 全 closed，公网 000）；课程仓库已推送（`master=1109912`，`ClassExamProject/go2cpp/` 4,361 文件）；`D:\Users\m\Downloads\mingdongyang.zip`（62.7 MB，视频+README）已生成。**恢复 douyin**：`bash scripts/restart_stack.sh`。

---

## 2. go2cpp 基座模块（32 个模块，25 点）

> 每个点给：模块名、loc、状态、douyin/demo 谁在用、关键文件、坑。

### 2.1 `bento`：38,232 行，跨平台事件驱动网络，douyin 的对照 server
`src/bento/`（44 文件、38,232 行）是自研的事件驱动网络库，提供 `bento::HttpServer`、`HttpClient`、WebSocket、QUIC、BWE（带宽估计）等。它的并发模型是**事件循环 + 线程池**（不是 GMP），所以和 `concurrency` 形成天然对照。douyin 的 `server/bento_adapter.cpp`（268 行）把 `bento::HttpServer` 适配成同样的 handler 接口，用于「同一份业务、两种运行时」的对照实验（`demo/06-gmp-vs-bento` 就是测这个）。**坑**：bento 的 `HttpServer` 在某些平台上需要额外的 `bento::io` 初始化，直接用会 segfault；照抄 `bento_adapter.cpp` 的初始化顺序。

### 2.2 `concurrency`：22,858 行，GMP 调度器 + Fiber + channel，核心中的核心
`src/concurrency/`（16 文件、22,858 行）是项目的心脏：`Scheduler`（P/M/G 模型、work-stealing、runqueue、park/wake、sysmon）、`Fiber`（用户态栈、上下文切换汇编）、`sync::Mutex/RWMutex/ConditionVariable/WaitGroup/Future/Channel`、`sync::Task`（可等待任务）。关键文件：`include/go2cpp/concurrency/scheduler.hpp`（`Scheduler` 类，`spawn` 在 `:1160`、`metrics` 在 `:420`、`observer` 在 `:201`）、`src/concurrency/scheduler.cpp`（`park` 在 `:4617`、`wake` 在 `:4800`、`runqput` 在 `:4043`、`Processor::steal` 在 `:572`）。**坑**：`sync::Mutex` 在持有期间如果调用阻塞 syscall（未 hook 的），会把 M 卡住；必须用 `go2cpp::sync::Mutex` 而不是 `std::mutex`，否则「一个 G 阻塞 = 一个 M 陪葬」，高并发下会死。

### 2.3 `network`：21,398 行，socket/HTTP/1.1/HTTP2/HTTP3/hook/io_uring
`src/network/`（23 文件、21,398 行）提供完整的网络栈：`network::http::Server`（`:743`）、`Client`（`:487`）、`Parser`（`:309`）、`Router`（`:617`）、`StaticFiles`；`http2/connection.hpp:243`、`http2/transport.hpp:121`；`io_backend.hpp:28`（epoll/kqueue/IOCP 抽象）；`socket.hpp:499 DialTCP`、`:505 ListenTCP`。douyin 的 118 条 API 全部由 `network::http::Server` 承载，跑在 Fiber 上。**坑**：`http::Server` 的 `serve_connection`（`:769`）必须在 fiber 里调用（每个连接一个 G），不要在主线程直接跑；HTTP/2 的 `MemoryTransport` 只用于测试，没有 TCP transport（`demo/06` 据此如实标注「HTTP/2 对比为内存级」）。

### 2.4 `media`：19,687 行，自研 WebRTC 栈，douyin 未用、demo/03 真实用
`src/media/`（32 文件、19,687 行）是自研 WebRTC：`RtpPacket`（`rtp_packet.hpp:112`）、`Rtcp`（SR/RR/NACK/REMB）、`Srtp`（`srtp.hpp:441/496/520`，AES-CM + HMAC-SHA1）、`JitterBuffer`（`jitter_buffer.hpp:182/188/230`）、`Rtx`（`rtx.hpp:425/302/229`，NACK/RTX 重传）、`Twcc`（`twcc.hpp:361`）、`GccController`（`gcc_controller.hpp:198/225`）。**关键事实**：douyin 的直播**不用这套**，用的是 MediaMTX（Go 外部二进制）；`src/media` 只在 `demo/03-media-webrtc` 里被真实调用（verify 87 项：SRTP 往返 300/300、篡改拒绝 50、重放拒绝 20/20、NACK 恢复率 95.2%）。**面试时别说「douyin 的直播是自研 WebRTC」**——这是两回事。

### 2.5 `os`：18,259 行，进程/文件/信号/系统监控，libc hook 的落点
`src/os/`（33 文件、18,259 行）提供进程管理、文件、信号、系统监控；**libc hook 的实现也在这里**（`hook.hpp:397` 等），把 `read/write/recv/send/connect/accept/sleep/poll` 等阻塞调用替换成「注册到 epoll + fiber 让出」的版本。这是「同步写法异步执行」的关键：业务代码写 `read(fd, ...)`，运行时实际是 fiber park + 可读事件唤醒。**坑**：hook 是进程级的，一旦启用，**所有**线程的 `read` 都会被 hook；`std::thread` 里的阻塞调用也会让出，但那是非预期行为——所以混合使用 `std::thread` 和 Fiber 时要小心，尽量全用 `Scheduler::spawn`。

### 2.6 `tunnel`：11,943 行，反向隧道/TLS/Schannel，公网 30001/30003 靠它
`src/tunnel/`（9 文件、11,943 行）实现反向隧道：客户端主动连服务器，建立一条可复用的多路复用连接，把本地端口映射到公网。TLS 层支持 OpenSSL 与 Windows Schannel。douyin 的公网入口 `https://8.148.80.173:30001` 就是：浏览器 → 服务器 30001 → SSH 反向隧道 → 本地 30081（`scripts/tls_proxy.py`）→ 30080/8888/8889。**注意**：当前实际用的是 **SSH 隧道**（`ssh -R`）而不是 `src/tunnel` 的代码；`src/tunnel` 是自研实现，能力更全（多路复用、TLS）但当前没接进 douyin 的部署链路。这是「基座有能力、部署用现成」的典型差异。

### 2.7 `debug`：11,622 行，`/debug/*` 端点，douyin 的可观测性全靠它
`src/debug/`（4 文件、11,622 行）提供 `DebugServer`（`debug_server.hpp:107`）与 `/debug/scheduler|fibers|sync|events|resources|dump` 六个端点。`DebugServer::RegisterScheduler(name, Scheduler&)` 让 `/debug/scheduler` 变成 `available:true`；JSON 字段包括 `processor_count`、`worker_count`、`runnable_total`、`runqueue{local,global}`、`sysmon_passes`、`processors[]`、`machines[]`、**`tasks[]`**（G 列表，不是 `fibers`）。`/debug/sync` 的 `fiber_waiters` 与 `native_waiters` 能证明「锁的等待者是 G 不是线程」。**坑**：`/debug/scheduler` 的 `tasks` 列表会很长（几十个 G），前端展示要分页/慢滚。

### 2.8 `p2p`：11,358 行，ICE/STUN/TURN/NAT 穿透，demo/04 用
`src/p2p/`（16 文件、11,358 行）实现 ICE/STUN/TURN：`stun_client.cpp:183`（Binding Request/Response、XOR-MAPPED-ADDRESS）、`ice_pair.cpp:175/258/380`（候选对、连通性检查）、`candidate.cpp:212/237`（host/srflx/relay 候选）、`turn_server.cpp:636`、`turn_client.cpp:203/306/343`。`demo/04-p2p` 真实调用了这些（verify 60 项：STUN 映射、候选三类、打洞、TURN 中继、NAT 四类）。**坑**：demo/04 修过一个 P0 bug——「打洞候选交换方向反转」（A/B 各自拿到自己的候选，检查包发回自己 socket，自环假成功），修正在 `punch_card.cpp:159-165`，verify 里加了「两侧端口互不相同」的断言。

### 2.9 `storage`：10,679 行，SQLite/KV/LevelDB 封装，douyin 的 DB 全走它
`src/storage/`（18 文件、10,679 行）提供 `storage::DB`（`db.hpp:676`，`Begin:749`/`Commit:754`）、`Rows`（`:556`）、`KV`（`kv.hpp:195`，`WriteBatch:77`、`Stats:157`）、LevelDB 封装。douyin 的 `store/` 全部通过 `storage::DB` 访问 SQLite（**0 处直接 `sqlite3_*`**），用 WAL 模式。`demo/06` 实测：SQLite 事务 vs 逐条 **17.14x**、加索引前后 **2.49x**、KV compaction 5 次。**坑**：`storage::DB` 的 `Begin` 不是「自动回滚」的 RAII，异常路径要手动 `Rollback`；生产 DB 曾被 agent 直接写坏过（`SQLITE_CORRUPT`），**任何 agent 都不许直接写 `data/douyin.db`**。

### 2.10 `app`：8,754 行，应用框架（KvTable、配置、中间件）
`src/app/`（12 文件、8,754 行）是应用层框架：`KvTable`（有序表，douyin 的「观看历史」「消息」用它）、配置加载、中间件（鉴权/日志/限流）。douyin 的 `store/` 里有些表用 `app::KvTable` 而不是 SQLite——这是「轻量数据用 KvTable、关系数据用 SQLite」的分工。**坑**：`KvTable` 是内存 + 持久化文件，不是事务性的；跨进程并发写会丢数据，**只适合单进程内使用**。

### 2.11 `distributed`：4,766 行，选主/租约/分布式锁/一致性，demo/05 用
`src/distributed/`（10 文件、4,766 行）实现 `LeaderElection::Join`（`cluster.cpp:498/661`）、`Candidate::Renew`（`:552`）、`ServiceRegistry::Register`（`:507/685`）、`DistributedLock::Acquire`（`:740`）、`LockHandle::Renew/Release`（`:721/799`）、`QueryElection`（`:876`）、`MetadataStore::Put/Get`（`:1524/1543/1617`）、`ExportSnapshot`（`:1667`）、`InstallSnapshot`（`:1684`）。`demo/05-distributed` 真实调用了这些（verify 49 项：选主切换、租约过期、锁竞争、宕机恢复）。**坑**：demo/05 修过一个真 bug——`reset` 在 HTTP fiber 内持 `m_life_mutex` 写锁，同线程快照 fiber 再取读锁，glibc `PREFER_WRITER_NONRECURSIVE` 抛 **EDEADLK**（空体 500、挂死 60s、verify 超时），改为 `ResetAsync` 后台线程（`cluster.cpp:441`）。

### 2.12 `config`：4,551 行，ini/env/分层配置
`src/config/`（5 文件、4,551 行）提供 ini 解析、环境变量覆盖、分层配置（默认 → 文件 → 环境 → 命令行）。douyin 的 `go2cpp.ini` 与 `/tmp/douyin-pub.ini` 都走它。**坑**：环境变量优先级最高，`DOUYIN_DB`/`DOUYIN_ADMIN_USERS` 这类变量会覆盖配置文件；隔离测试实例时要显式设置 `DOUYIN_DB` 指向副本，否则会连到生产库。

### 2.13 `rd_net`：4,170 行，RDMA/高性能网络（部分平台）
`src/rd_net/`（3 文件、4,170 行）是 RDMA/高性能网络的封装，只有在支持的平台上才有意义（WSL2 一般不可用）。它的存在说明项目不只有 socket 一种传输；但**日常开发不用碰它**，除非你在做 RDMA 相关的特性。

### 2.14 `rpc`：3,872 行，RPC 框架
`src/rpc/`（7 文件、3,872 行）是一个轻量 RPC 框架（序列化 + 调用 + 超时 + 重试）。douyin 没有用它（douyin 走 HTTP），但 `distributed` 的节点间通信、`demo/05` 的多节点场景可能间接用到。**读它的时候重点看「调用失败怎么处理」**，这是 RPC 框架最容易出 bug 的地方。

### 2.15 `json`：2,701 行，手写 JSON（SAX/DOM），douyin 的编解码
`src/json/`（8 文件、2,701 行）是手写 JSON：SAX 解析器（流式，低内存）、DOM（树）、序列化。douyin 的所有请求/响应编解码都走它（**douyin 源码里没有 nlohmann/json**）。`demo/02` 的 MCP 也用它。**坑**：手写 JSON 对 `\u` 代理对（surrogate pair）的处理要特别注意——douyin 之前修过一个 bug：`\u` 代理对被拆成两个非法码点、乱码，修在 `handlers.cpp:277`。

### 2.16 `metrics`：2,371 行，指标采集
`src/metrics/`（3 文件、2,371 行）提供计数器/直方图/仪表盘，可以导出到 `/metrics`（Prometheus 格式）或内部 `/debug/resources`。douyin 的 QPS/延迟统计、`demo/01` 的曲线数据来源之一。**坑**：指标是**进程内**的，多进程部署时要聚合；`/debug/resources` 里的 `vm_rss_kb`/`threads` 来自 `/proc/self`，不是 metrics。

### 2.17 `relay`：2,396 行，中继/转发
`src/relay/`（4 文件、2,396 行）是中继/转发组件，用于「两个客户端不能直连时，经服务器转发」。它和 `p2p` 的 TURN 中继是不同层次：`p2p` 的 TURN 是 ICE 的一部分，`relay` 是应用层的中继（可承载任意协议）。**当前 douyin 没直接用它**，但公网部署时隧道+代理的组合在概念上类似。

### 2.18 `hash`：1,721 行，MD5/SHA/CRC
`src/hash/`（6 文件、1,721 行）提供 MD5/SHA1/SHA256/CRC32 等。douyin 用它做密码哈希、文件校验、ETag。**坑**：密码哈希不要直接用裸 SHA256（要加盐 + 多轮），douyin 的 `auth.h` 里有现成的 `HashPassword` 实现，别自己造。

### 2.19 `logging` / `log`：1,798 / 224 行，日志
`src/logging/`（1 文件、1,798 行）是结构化日志：级别、字段、异步落盘、轮转；`src/log/`（1 文件、224 行）是更轻的日志封装。douyin 的 `/tmp/douyin-pub.log` 就是它写的。**坑**：日志里**不要打印 API key / 密码 / token**——`demo/02` 的 verify 有一项 `server_hides_key` 专门检查这个。

### 2.20 `encoding`：1,524 行，base64/hex/url
`src/encoding/`（4 文件、1,524 行）提供 base64/hex/url 编解码。douyin 的 JWT、URL 参数、图片 data-uri 都用到。**坑**：URL 编码要用 `encodeURIComponent` 等价的实现（`+` 要编码成 `%2B`），手写容易漏。

### 2.21 `reflect`：1,497 行，反射辅助
`src/reflect/`（4 文件、1,497 行）是轻量反射：字段名、类型信息、序列化辅助。`config` 和 `json` 的自动绑定依赖它。**坑**：反射有运行时开销，热路径不要用；douyin 的 handler 里基本是手写序列化。

### 2.22 `frame`：657 行，帧同步/序列化
`src/frame/`（1 文件、657 行）是帧协议：长度前缀 + 校验 + 分片。`tunnel`/`rpc` 的底层帧格式用它。**坑**：帧长度字段是 32 位，单帧上限 4GB；实际用的时候要限制在 1MB 以内，避免内存爆。

### 2.23 `math`：1,062 行，数学/统计
`src/math/`（3 文件、1,062 行）提供统计（均值/分位数/直方图）、随机数、数值工具。`demo/01`/`demo/06` 的 P50/P99 计算用它。**坑**：分位数计算要明确「哪种分位」（nearest-rank vs interpolation），不同实现结果会差一点；报告里写清口径。

### 2.24 `platform`：1,112 行，Linux/Windows 抽象（TLS、syscall）
`src/platform/`（6 文件、1,112 行）抽象平台差异：TLS（OpenSSL/Schannel）、syscall、文件路径、时间。douyin 的 TLS（公网 HTTPS）走它。**坑**：Windows 的 Schannel 与 OpenSSL 行为有差异（如证书校验、ALPN），跨平台测试要分别跑。

### 2.25 `p2p`/`tunnel`/`relay` 三件套的分工
三个模块容易混：`p2p` 解决「两个客户端怎么直连」（ICE/STUN/TURN，UDP/TCP 打洞）；`tunnel` 解决「内网服务怎么暴露到公网」（反向隧道，客户端主动连出）；`relay` 解决「不能直连时怎么经服务器转发」（应用层中继）。**douyin 的公网用的是 tunnel 思路（SSH 反向隧道）+ 一个 Python TLS 代理**，不是 `src/tunnel` 的代码；`demo/04` 演示的是 `p2p`。理解这个分工，面试时不会被问倒。

---

## 3. douyin 应用（15 点）

### 3.1 位置与规模：`user/modules/app/douyin/`，31 文件 / 16,560 行 C++
douyin 是 `user/modules/app/` 下的一个应用，31 个 C++ 文件、**16,560 行**（不含前端）。目录结构：`server/`（HTTP 服务、handler、路由、鉴权、静态文件）、`store/`（DAO、schema、数据库连接池）、`static/`（前端，289KB `app.js` + 52KB `styles.css` + 竖屏 40KB `portrait.js`）、`data/`（SQLite 库）、`docs/`。**入口是 `main.cpp`（407 行）**：解析配置、初始化 DB/调度器、注册 118 条路由、启动 `http::Server`。

### 3.2 服务端：`gmp_http_server.cpp`（638 行）+ `handlers.cpp`（5,700 行，118 路由）
`server/gmp_http_server.cpp` 用 `go2cpp::http::Server` + `Scheduler` 起服务：每个连接 spawn 一个 Fiber，handler 在 fiber 里跑。`server/handlers.cpp` 是 5,700 行的巨型文件，注册了 **118 条路由**（feed/视频/评论/弹幕/点赞/收藏/合集/历史/搜索/消息/发布/后台/直播…）。**坑**：`handlers.cpp` 太大，改之前先 `grep 'route_add'` 定位；路由注册集中在文件末尾（`:1819` 附近），不要在中间插入。

### 3.3 并发：所有请求跑在 Fiber 上，`sync::Mutex` 40 处
douyin 的每个请求都是一个 G（Fiber），不是线程池。`sync::Mutex` 在 douyin 里出现 **40 次**、`ConditionVariable` 2 次——这些锁的等待者是 G，不是线程（`/debug/sync` 的 `fiber_waiters` 可证）。**这是 douyin 能证明 go2cpp 的核心**：如果换成 `std::mutex`，一个 G 阻塞会带走一个 M，4 个 P 很快被占满，高并发下直接死。**面试演示**：并发打 `/api/feed` 时看 `/debug/scheduler` 的 `runnable_total` 与 `processors[].queued`，能实时看到 G 在 4 个 P 上分摊。

### 3.4 存储：`store/` 走 `go2cpp::storage::DB`，0 处直接 `sqlite3_*`
douyin 的所有 DB 访问都通过 `go2cpp::storage::DB`（SQLite + WAL），`store/dao.cpp`/`dao_social.cpp`/`dao_live.cpp` 里**没有一处直接调用 `sqlite3_*`**。表结构在 `store/schema.sql`（users/videos/comments/danmaku/collections/collection_videos/messages/likes/favorites/history/sessions…）。**坑**：schema 变更是手工迁移（没有 migration 框架），改表要同时改 `schema.sql` 与现有库（`ALTER TABLE`），并且**先在隔离实例上验证**，别直接改生产。

### 3.5 鉴权：`server/auth.h`（JWT-ish + session），登录/注册/封禁
`server/auth.h`（113 行）实现 token 签发/校验、session、密码哈希（加盐多轮 SHA256）。登录后 token 存 `sessionStorage`（H41 修复过「刷新掉登录」的问题）；封禁用户时 `RevokeUserTokens` 让已签发的 token 立即失效（`handlers.cpp:4288`）。**坑**：封禁的 BanGate（`handlers.cpp:1827`）只拦 token，**不拦内容可见性**——被封禁用户的历史内容仍能在 feed/详情看到（H55 的 P1，未修）。

### 3.6 前端：`app.js` 289KB 原生 JS（无框架）+ 52KB CSS
`static/app.js` 是单文件 SPA（289KB，无 React/Vue/jQuery），用 hash 路由（`#/feed`、`#/video/:id`、`#/search?q=`）。`static/styles.css` 52KB 是桌面版样式。**为什么不引框架**：演示要证明「后端是 C++」，前端越轻越好；单文件也方便直接改。**坑**：`app.js` 太大，改之前先 `grep 'function '` 找入口；所有 API 调用集中在 `api()` 函数，不要散落。

### 3.7 竖屏模式：`portrait.js` 40KB + `portrait.css` 14KB，设置里切换
H86 新增的竖屏模式：`portrait.css`（620 行）+ `portrait.js`（1,073 行），实现 `100dvh` 全屏 + `scroll-snap-type: y mandatory`（滚轮/键盘↑↓/触摸切屏）+ 右侧操作栏 + 底部信息 + 顶部「关注|推荐」+ **双击点赞** + **评论半屏抽屉**。入口在设置页「界面模式 → 竖屏模式」，`localStorage douyin_ui_mode=portrait|desktop`，**默认 desktop**，切换立即生效、刷新保持。verify 29 项（`scripts/verify_portrait_ui.py`）。**坑**：竖屏内作者/话题链接仍跳桌面版二级页（没做竖屏内主页），这是已知未做项。

### 3.8 直播：MediaMTX v1.15.5（Go 外部二进制，47.9MB），不是 go2cpp
douyin 的直播用 **MediaMTX**（`/tmp/mediamtx/mediamtx`，47.9MB Go 二进制）提供 WebRTC（WHIP/WHEP）/HLS/RTMP：`webrtcAdditionalHosts: [127.0.0.1, 8.148.80.173]`、`rtmpAddress: 127.0.0.1:1935`、`hlsAddress: 127.0.0.1:8888`、`webrtcLocalTCPAddress: 127.0.0.1:30003`。douyin 只负责信令对接（`/whip` `/whep` 路由 + 播放器）。**关键事实**：`src/media`（自研 WebRTC）**没有接进 douyin**，只在 `demo/03` 单独演示。面试被问「直播是不是自研 WebRTC」时，**必须如实说不是**。

### 3.9 公网：SSH 隧道 → 30081 TLS 代理 → 30080/8888/8889
公网入口 `https://8.148.80.173:30001` 的链路：浏览器 → 服务器 30001（sshd）→ SSH 反向隧道 → WSL 的 30081（`scripts/tls_proxy.py`，Python）→ 按路径分流：`/whip` `/whep` → 8889、`/hls` → 8888、`/demo/0N` → 3030N、其余 → 30080（douyin）。TLS 用自签 CA（`static/douyin-ca.crt`，SAN 含 IP）。**坑**：`tls_proxy.py` 里有 4 个踩过的坑（剥离前缀、转发 POST body、OPTIONS 204+CORS、`Connection: close`、ALPN http/1.1），**不要"简化"**。

### 3.10 调试端点：`/debug/scheduler` 等由 `go2cpp::debug::DebugServer` 提供
douyin 起服务时设 `GO2CPP_DEBUG_HTTP_PORT=39115`，`DebugServer` 在 127.0.0.1:39115 提供 `/debug/scheduler|fibers|sync|events|resources|dump`。`/debug/scheduler` 的 JSON 里有 `processor_count`、`worker_count`、`runnable_total`、`runqueue`、`processors[]`、`machines[]`、`tasks[]`；`/debug/sync` 有 `held`/`waiters`/`fiber_waiters`/`native_waiters`。**这是 douyin 能证明 go2cpp 的最直接证据**（面试演示时打开这个页面）。

### 3.11 go2cpp 占比：后端 87.6% 代码量 / 100% 运行时，能力面 4/6
量化口径：douyin 自己 16,560 行，它 include 到的 go2cpp 模块（bento 38,276 + concurrency 22,450 + network 21,420 + debug 11,626 + storage 10,697 + app 8,766 + json 2,709 + platform 1,118）**117,062 行**，占比 **87.6%**；运行时 **118/118 条 API 100% 经过 go2cpp 的 HTTP 栈 + Fiber**；`go2cpp::` 命名空间调用 **76 处**、`#include` **18 次**；能力面 6 项里覆盖 **4 项**（HTTP/并发/存储接入/可观测），媒体与前端 **0%**。

### 3.12 占比口径：别只给一个数，要分维度
用户曾批评「不能这样比较，多重比较」。正确的说法：**后端链路** go2cpp 代码量 87.6% / 运行时 100%；**能力面** 4/6 = 66.7%；**系统整体**（含 MediaMTX 媒体 + 原生 JS 前端）go2cpp ≈ 65%；**不可替代性**：HTTP/调度/锁/TLS/debug 只有 go2cpp，SQLite/MediaMTX 是外部件（接入层 go2cpp、引擎不是）。面试时一句话：「后端基本全是 go2cpp（85–90%），整个系统连媒体和前端一起算大概 65%」。

### 3.13 已知短板：媒体靠 MediaMTX、前端无框架、公网靠 SSH 隧道
三个短板要主动说：① **直播媒体**是 MediaMTX（Go），不是自研；② **前端**是原生 JS（289KB 单文件），没有组件化/工程化；③ **公网穿透**是 SSH 反向隧道 + Python TLS 代理，不是 `src/tunnel` 的自研实现（也没用 wireguard）。这三块都不算 go2cpp 的能力，**不能拿来吹**。

### 3.14 历史事故：生产 DB 被直接写坏过，禁止 agent 再碰
最严重的一次事故：agent 直接写生产 `user/modules/app/douyin/data/douyin.db`（380,928 → 696,320 字节），导致 `SQLITE_CORRUPT(11): database disk image is malformed`；只 `git checkout` 主文件不够（WAL 不一致），必须删 `douyin.db-wal`/`-shm` 再恢复备份（`/var/tmp/douyin-backup-*.db`）+ 重放 `seed_comments_real.py --apply`。**纪律**：任何 agent 不许直接写 `data/douyin.db`；隔离测试用 `DOUYIN_DB` 指向 `/var/tmp` 副本 + `VACUUM INTO` + `cp -al data/media`。

### 3.15 启动/关闭：`restart_stack.sh` 起，按 PID `SIGTERM` 关
启动：`bash scripts/restart_stack.sh`（起 douyin 30080 + TLS 代理 30081 + MediaMTX 8888/8889/1935 + 双隧道 30001/30003，最后跑 `verify_stack.sh` 18 项到 `STACK OK`）。关闭：**按 PID `SIGTERM`**（不要 `pkill -x`），停完验证 `30080/30081/8888/8889/1935/30003` 全 closed + 公网 healthz = 000。**注意**：`restart_stack.sh` 不重新编译；如果二进制丢了（被并行 agent 的 cmake 清掉），先 `cmake --build .build-gmp --target douyin -j8`。

---

## 4. 6 个 demo 套件（10 点）

### 4.1 `01-gmp`（30301，6,018 行，verify 69/0）：GMP 全家桶
覆盖：调度器 P/M/G 实时状态（读 `/debug/scheduler`）、runqueue/steal/park/wake、Fiber 100/1000/10000 并发与加速比、`sync` 原语全套（Mutex/RWMutex/CondVar/Channel/Future）、`std::mutex` vs `sync::Mutex` 对比、GMP vs bento 对照。**UI**：6 张卡片 + 实时曲线（runnable/fibers_alive/park rate/sync::Mutex ops）+ 11 个按钮。**亮点**：`baseline_probe`（536 行）真实拉 30201 并给每个字段标 provenance；`all_scenarios`（535 行）一键 7 行并排表。

### 4.2 `02-mcp-monitor`（30302，5,428 行，verify 49/0）：C++ MCP 监控
用项目自带 `mcp/` 的 `mcp_core`（`-DGO2CPP_WITH_MCP=ON`）实现 **stdio JSON-RPC 2025-06-18**：`initialize` 必须带 apiKey（否则 `-32001`）、`tools/list`、`tools/call`；工具 `gmp_status`（读 30201 五个端点）、`run_command`（白名单前缀）。**UI**：API-key 掩码、连接、工具卡片、调用历史（筛选/分页/聚合）、错误 key 一键演示（显示 HTTP 401 + `-32001` 原文）。**坑**：必须 `MCP_API_KEY=demo-key` 启动，否则拒绝（exit 2）。

### 4.3 `03-media-webrtc`（30303，5,214 行，verify 87/0）：自研 WebRTC
6 个场景真实调用 `src/media`：RTP/RTCP（解析成功率 100%、RTP 540 包）、SRTP（往返 300/300、篡改拒绝 50、重放拒绝 20/20）、jitter buffer（重排/丢包）、NACK/RTX（恢复率 95.2%）、TWCC/GCC（目标码率曲线）。**UI**：6 卡 + 输入参数（丢包率/抖动/流数）+ 一键全跑汇总表。**未做**：DTLS 全握手（固定 master key，仅 SRTP 数据面）、ICE 仅 host 回环。

### 4.4 `04-p2p`（30304，4,761 行，verify 60/0）：NAT 穿透
STUN 映射、ICE 候选（host/srflx/relay）、打洞（连通性检查 + 逐步骤日志）、TURN 中继、NAT 类型探测（四类）、公网只读 TCP 探测。**UI**：6 卡 + 一键全跑汇总表 + 事件日志。**修复的 P0**：打洞候选交换方向反转（自环假成功）→ `punch_card.cpp:159-165`，verify 断言两侧端口互不相同。

### 4.5 `05-distributed`（30305，5,060 行，verify 49/0）：分布式
多节点、选主（term/leader）、租约（续租/过期）、分布式锁（竞争/排队）、一致性（读己之写）、故障注入（kill leader → 重选耗时）。**UI**：SVG 拓扑（节点/角色/term/复制链路）+ 6 卡 + 事件日志（可导出 JSON）。**修复的真 bug**：`reset` 自死锁（EDEADLK）→ `ResetAsync` 后台线程（`cluster.cpp:441`）。

### 4.6 `06-network-storage`（30306，4,562 行，verify 111/0）：网络+存储
HTTP/1.1 并发矩阵（keepalive vs close，P50/P99）、HTTP/2 多路复用 vs HTTP/1.1 队头阻塞（8 流：H1 0.410ms → H2 0.052ms，**7.95x**）、epoll 多路复用（注册 1 万 socket）、SQLite 事务 vs 逐条（**17.14x**）/索引前后（**2.49x**）、自研 KV compaction（5 次）、公网 TLS（手写 ClientHello，`0x0303`/312ms）。**UI**：6 卡 + 一键全跑 5 行汇总表 + 每卡 file:line。

### 4.7 总目录：`demo/README.md`（编译/启动/验收/公网/停止）
`demo/README.md` 是 6 个 demo 的总目录：总览表（能力/行数/verify/端口/本机+公网地址）、前置（编译基座 + 6 个 demo、起 30201 指标源）、逐个启动命令、逐 demo 验收命令、公共说明（UI/数据来源/公网/停止/截图）。**新 agent 从这里开始最快**。

### 4.8 公网：`https://8.148.80.173:30001/demo/0N/`
`tls_proxy.py` 的 `pick()` 按路径分流：`/demo/01/`→30301 … `/demo/06/`→30306（strip 前缀）。demo 的 UI 必须用**相对路径**（`./api/...`），否则公网下 404。验证：`curl -sk https://8.148.80.173:30001/demo/01/` → 200。

### 4.9 视频：`docs/demos/demo-videos/*.mp4`（6 段，1920×1080/25fps/≥24s）
6 段演示视频：`01-gmp.mp4`（25.4s）、`02-mcp.mp4`（24.1s）、`03-media.mp4`（24.2s）、`04-p2p.mp4`（24.1s）、`05-distributed.mp4`（24.1s）、`06-network-storage.mp4`（24.2s）。录制方式：Playwright 打 `http://127.0.0.1:3030N/`（真实点击前 3 个按钮 + 滚动），ffmpeg `libx264 -preset medium -b:v 4M -r 25`。**规范**：`viewport = record_video_size`、`dsf=2`、**`-r 25`**（源 25fps，补 30 会卡）。

### 4.10 约束：只占 30301–30306，不碰生产端口
demo 只占 **30301–30306**；不碰 **30080**（douyin）、**39115**（douyin debug）、**30200/30201**（gmp_demo；30201 只读）。并行 agent 各自独占端口段。**坑**：`demo/06` 内部用 30316/30326 子端口，属于它自己的范围；`30000`/`30002` 是别人的（turnserver/relayd），**永远不杀**。

---

## 5. 验证与质量基线（15 点）

### 5.1 编译门槛：0 error 0 warning 才算过
每个 demo 与 douyin 的编译要求都是 **0 error / 0 warning**（开启 `-Wall -Wextra -Werror` 相关配置时）。编译命令：`cmake --build .build-gmp --target <target> -j8`。**坑**：增量编译很容易「看起来成功」其实没重编（源文件 mtime 没变），改完代码要 `touch` 源文件或 `--clean-first` 强制重编；H83 验收 demo/04 时就是先 `touch` 全量重编才确认 0/0。

### 5.2 单元测试：`ctest` 678 个测试源
`tests/` 有 678 个测试文件、37 万行，跑法 `ctest --test-dir .build-gmp --output-on-failure`。Linux/WSL2 上全绿；Windows MSVC 有单独验证轮（`docs/longrun/` 里有记录）。**测试风格**：每个测试输出 `checks=N failures=0` 的统计，不要只看进程退出码——有些测试即使有失败也返回 0，必须解析输出。**坑**：全量 ctest 很慢（几十分钟），日常只跑相关模块的测试子集（`ctest -R <module>`）。

### 5.3 demo 验收：`scripts/verify_demo0X.py`，合计 425 项
每个 demo 有对应的 `scripts/verify_demo0X.py`，输出 `checks=N failures=0`：01 → 69 项、02 → 49 项、03 → 87 项、04 → 60 项、05 → 49 项、06 → 111 项，**合计 425 项**。验收脚本会起服务、打 API、断言真实数字（不是「页面能打开」这种弱断言）。**坑**：verify 脚本会自起服务并占用端口（如 demo02 的 30302），如果已有实例在跑会「拒绝启动」，要先停旧实例；demo02 还必须带 `MCP_API_KEY`。

### 5.4 douyin 冒烟：`scripts/verify_stack.sh` 18 项到 `STACK OK`
`verify_stack.sh` 是 douyin 全栈的冒烟测试：检查 douyin 30080、TLS 代理 30081、MediaMTX 8888/8889/1935、双隧道 30001/30003、healthz、静态资源、`/debug/scheduler`、118 条路由抽样等共 18 项，最后一行输出 `STACK OK`。**坑**：它只验证「服务在、端口通」，不验证业务正确性；业务正确性靠 `verify_multi_user_20_scenarios.py` 等场景脚本。

### 5.5 多用户场景：必须用隔离实例，别打生产
`scripts/verify_multi_user_20_scenarios.py` 与 `batch2` 会**修改 `users.status`**（封禁/解封），如果在生产库上跑，会把真实用户状态改乱。**正确做法**：`DOUYIN_DB=/var/tmp/douyin-test-*.db`（用 `VACUUM INTO` 从生产复制）+ `cp -al data/media` + 端口 30196–30199，并且设 `DOUYIN_ADMIN_USERS=user01`（否则 4 个 admin UI 用例会失败，104/4 → 109/0）。

### 5.6 稳定性基线：10 套件 415/0、RSS +0.00%、FD +0%
H51 的稳定性验证结果：10 个测试套件共 415 项全过、0 失败；跑满 30 分钟后 RSS 增长 **+0.00%**（预热后）、FD 增长 **+0%**、healthz 30/30 全 200。**这套数字是「没有内存泄漏/句柄泄漏」的证据**。**坑**：RSS 要在预热（前 2 分钟）之后再测，否则会把 JIT/缓存的一次性增长算成泄漏。

### 5.7 性能基线：WHEP 223ms vs HLS 2030ms、API P99 0.6–1.0ms 等
五条基线：① **WHEP 延迟 223ms vs HLS 2030ms**（快 9 倍）；② 首帧 1495ms；③ 100 房间 P99 **198.8ms**；④ API P99 **0.6–1.0ms**；⑤ 聊天 DOM 上限 120 条（防内存膨胀）。**注意**：这些数字有明确的测试条件（同机、同窗口、绑核），复测时要保持条件一致，否则数字对不上会被质疑。

### 5.8 GMP 实测：100 并发下 runnable 0→56、每 P queued [15,14,14,13]
H62 的实测（`demo/01`/`gmp_demo`）：空载时 `runnable_total=0`；100 并发打 `/work?n=5000000` 时 `runnable_total=56`、`runqueue.local=56`、**每个 P 的 queued = [15,14,14,13]**（4 个 P 全 `kRunning`）、`tasks`（G 列表）2→102、**park_total/wake_total 各 +15999（严格成对）**、**steal_ok +424**、`/debug/sync` 的 `fiber_waiters=3`（`native_waiters=0`）。**关键**：`n=200000` 太快（2ms），4 个 P 直接吸收，`runnable` 恒 0，**必须 `n=5000000`** 才看得到排队。

### 5.9 媒体实测：SRTP 300/300、篡改拒绝 50、重放拒绝 20/20、NACK 恢复 95.2%
`demo/03` 的真实数字：SRTP 加解密往返 **300/300** 成功、篡改 auth tag 被拒 **50 次**、截断包被拒 **15 次**、重放包被拒 **20/20**、窗口内乱序接受 10/10；NACK 场景丢包率 20% 时恢复率 **95.2%**；RTP/RTCP 解析成功率 **100.0%**（RTP 540 包、RTCP 108 块）。**意义**：这些数字证明 `src/media` 的加解密与重传是**真实现**，不是 mock。

### 5.10 存储实测：SQLite 事务 17.14x、索引 2.49x、KV compaction 5 次
`demo/06` 的实测：1 万条插入，**事务 31.7ms vs 逐条 543.1ms（17.14x）**；同一聚合查询加索引前后 P50 **2.269ms → 0.900ms（2.49x）**，`EXPLAIN` 原文从 `SCAN events` 变 `SEARCH events USING COVERING INDEX`；KV 在 `max_sstables=2` 下四阶段快照（SST 0→1→2）触发 **compaction 5 次**、目录 5.43MiB。**注意**：逐条插入用的是 NORMAL+WAL（不是最坏情况），报告里要写清条件。

### 5.11 变异要求：改坏→红→还原→绿
修复 bug 或新增接口时，必须做变异验证：把修复点改坏 → 跑测试看它**变红** → 还原 → 再跑**变绿**，并记录每步的命令与输出摘要。**没有变异的「修复」不算修复**（可能只是测试没覆盖到）。无法变异时（如时序问题）要写清原因并给替代证据（如 ASan/UBSan 报告、多次重复运行的稳定性数据）。

### 5.12 证据标准：`file:line` / 命令+数字 / commit hash
每个结论必须有三种证据之一：**`file:line`**（代码位置）、**命令 + 输出数字**（如 `checks=49 failures=0`）、**commit hash**。禁止「应该没问题」「大概」「基本可用」这类模糊表述。**性能数字**必须给环境（WSL2/Windows）、绑核策略、轮数、中位、CV，否则不可比。

### 5.13 失败纪律：失败必须写成失败，未做项必须列明
如果某项没跑通，就写「未跑通 + 原因 + 下一步」，**不能写成通过**。用户明确批评过「把失败写成成功」的行为。未做项要单独列出，每条附理由（如「HTTP/3 未做：picoquic 默认 OFF，未启用」）。**交接时尤其重要**：新 agent 会按你写的「未做项」继续，写漏了就是坑。

### 5.14 提交纪律：指名文件，禁止 `git add -A` / 裸 commit
`git add <具体路径>` + `git commit -m "..." -- <具体路径>`，**一个逻辑单元一个 commit**。禁止 `git add -A`（会扫进别人的改动）和裸 `git commit`（会提交整个暂存区，把并行 agent 暂存的文件一起带走——2026-11-08 实测发生过）。提交前 `git status` 确认暂存区只有自己的文件。**message 格式**：`type(scope): subject` + 正文 What/Why/How + `Refs:`/`Verified:`。

### 5.15 推送：必须在 Windows 侧，WSL 的 `git push` 会因 DNS 失败
WSL 里 `getent hosts github.com` 返回 `::1`，`git push` 必然报 `Failed to connect to github.com port 443`。**推送一律在 Windows 侧**：`python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py`（内部用 `subprocess` 调 `git push`，并核对远端 hash）。如果 Windows 直连 GitHub 也失败（`schannel: failed to receive handshake`），改用 gitee 镜像。**注意**：`push_all.py` 会把当前分支推到 GitHub 的 `feat/isolated` 和 `main` 两个 ref，别在错误的分支上跑。

---

## 6. 运行 / 部署 / 运维（12 点）

### 6.1 起全栈：`bash scripts/restart_stack.sh`
`restart_stack.sh` 是**唯一允许的生产重启脚本**：它会停旧进程、起 douyin（30080，`GO2CPP_DEBUG_HTTP_PORT=39115`）、TLS 代理（30081）、MediaMTX（8888/8889/1935）、双 SSH 隧道（30001/30003），最后调用 `verify_stack.sh` 验证 18 项。**坑**：① 它**不重新编译**，二进制丢了要先 `cmake --build .build-gmp --target douyin`；② 它会在 `/tmp` 下准备配置（`/tmp/douyin-pub.ini`、`/tmp/mediamtx/`），**不要手工改这些文件**（重启会被覆盖）；③ 跑完必须看到 `STACK OK`，否则看 `verify_stack.sh` 哪一项失败。

### 6.2 验证：`bash scripts/verify_stack.sh` → `STACK OK`
`verify_stack.sh` 有 18 项检查：端口、进程、healthz、静态资源、`/debug/scheduler`、CORS 预检、隧道、MediaMTX 等，最后一行 `STACK OK`。**用法**：重启后跑一次；平时怀疑服务异常也可以跑。**注意**：它依赖 `curl` 与 `ss`，在 WSL 里正常；如果在别的环境跑，先确认这两个命令存在。

### 6.3 关全栈：按 PID `SIGTERM`，不要 `pkill -x`
关闭 douyin 全栈的正确方式：先 `ps aux | grep -E 'douyin|tls_proxy|mediamtx|ssh.*3000[13]'` 找 PID，再逐个 `kill -TERM <pid>`（等 3 秒），还活着的 `kill -KILL`。**禁止 `pkill -x`**：它会误杀同名进程（比如别的项目的 `ssh`），也会把系统 `sshd` 匹配进去。关闭后验证：`30080/30081/8888/8889/1935/30003` 全 closed，公网 healthz = `000`。

### 6.4 公网入口：`https://8.148.80.173:30001`，按路径分流
公网入口的分流规则（`tls_proxy.py` 的 `pick()`）：`/whip` `/whep` → 8889（MediaMTX WebRTC）；`/hls` → 8888（MediaMTX HLS）；`/demo/01`..`/demo/06` → 30301..30306（6 个 demo，strip 前缀）；其余 → 30080（douyin）。TLS 用自签 CA（`static/douyin-ca.crt`，SAN 含 IP），浏览器首次访问要信任 CA。**坑**：`/whipp`、`/whep` 必须是 POST（GET 返回 405 是正常的）；`OPTIONS` 预检由代理直接回 204。

### 6.5 TCP ICE：30003 隧道
MediaMTX 的 WebRTC 用 TCP ICE（`webrtcLocalTCPAddress: 127.0.0.1:30003`），公网通过 SSH 反向隧道 `-R 0.0.0.0:30003:127.0.0.1:30003` 暴露，`webrtcAdditionalHosts` 含 `8.148.80.173`，所以浏览器拿到的候选是 `8.148.80.173:30003`（TCP）。**为什么不 UDP**：UDP 打洞需要 STUN/TURN 与防火墙配合，当前用 TCP ICE 更稳（延迟略高但实测 223ms 可用）。**坑**：30003 端口属于 douyin 的直播链路，别拿它做别的用途。

### 6.6 GMP 指标源：`GO2CPP_DEBUG_HTTP_PORT=30201 ./.build-gmp/gmp_demo`
`examples/gmp_demo`（628 行）是独立的 GMP 指标服务：业务 30200（`/work?n=`、`/park?ms=`、`/spawn?n=`、`/hold?ms=`），debug 30201（`/debug/scheduler` 等）。demo 01/02/06 都读 30201，**演示前必须先起它**。启动命令：`GO2CPP_DEBUG_HTTP_PORT=30201 setsid nohup ./.build-gmp/gmp_demo > /tmp/gmp-demo.log 2>&1 &`。**坑**：它是后台进程，杀掉后 demo 的 `gmp_status` 会返回「30201 不可达」的结构化错误（这是预期行为，不是 bug）。

### 6.7 MCP 演示：`MCP_API_KEY=demo-key ./.build-gmp/demo02_mcp --port 30302 --no-stdio`
demo02（MCP 监控台）**必须带 API key** 启动，否则拒绝启动（exit 2，stderr 打印 `[mcp] ERROR: refusing to start without an API key`）。带 key 后：`/` 是 UI，`/api/*` 是工具调用。**坑**：key 会出现在进程环境里，`ps e` 能看到；演示用 `demo-key` 这种占位值即可，**不要用真实凭据**。verify 脚本会自动带 key 起停，不需要手工起。

### 6.8 竖屏 UI：设置里切换，`localStorage` 持久化
douyin 的竖屏模式入口：顶栏齿轮 →「界面模式」→「竖屏模式（手机版）」。切换后写 `localStorage.douyin_ui_mode = "portrait"`，刷新保持；切回「桌面版」写 `"desktop"`。**也可以**直接在控制台 `localStorage.setItem('douyin_ui_mode','portrait'); location.reload()`。**坑**：竖屏模式下作者/话题链接仍跳桌面版二级页（未做竖屏内主页），这是已知未做项。

### 6.9 数据库：`data/douyin.db`（WAL），agent 禁止直接写
douyin 的 SQLite 库在 `user/modules/app/douyin/data/douyin.db`（WAL 模式，`-wal`/`-shm` 同级）。**任何 agent 不许直接写它**（曾导致 `SQLITE_CORRUPT`）。备份的正确方式：`sqlite3 douyin.db "VACUUM INTO '/var/tmp/douyin-backup-$(date +%s).db'"`（在线一致快照，不会破坏 WAL）。**隔离测试**：复制备份到 `/var/tmp`，用 `DOUYIN_DB=/var/tmp/xxx.db` 指过去，再 `cp -al data/media` 共享媒体文件。

### 6.10 隔离实例：30196–30199、`/var/tmp/douyin-*`、`cp -al data/media`
跑破坏性测试（多用户封禁/解封、批量发布）时的标准隔离方案：端口 **30196–30199**、DB `/var/tmp/douyin-test-*.db`（`VACUUM INTO` 复制）、媒体 `cp -al data/media /var/tmp/douyin-media`（硬链接，省空间）、环境变量 `DOUYIN_DB=... DOUYIN_ADMIN_USERS=user01`。**为什么必须隔离**：这些测试会改 `users.status`，在生产上跑会把真实用户封了；而且生产库是 git-tracked 的，改了会污染工作区。

### 6.11 课程仓库：`git.wpsit.cn/.../mingdongyang`，`ClassExamProject/go2cpp/`
课程仓库 `https://git.wpsit.cn/hzau-2028-cpp-tasks/mingdongyang`（Gitea），`master` 分支，落点 `ClassExamProject/go2cpp/`（**注意**：用户口述的 `src/master/ClassExamProject/go2cpp` 不存在，远端顶层就是 `ClassExamProject/`）。当前 `master=1109912`，4,361 文件、97MB，排除了 `.build-*`、`app/`、视频、DB、日志。**推送凭据**：用户名 `mingdongyang` + 密码（用户提供过，**不落盘**）；读匿名可用，写必须认证。

### 6.12 交付包：`D:\Users\m\Downloads\mingdongyang.zip`（62.7MB）
按课程要求（图片：「以 xx.zip 形式上传，命名 git仓库名.zip」）生成的交付包：**只有 2 个文件**——`douyin-today.mp4`（65.1MB，7 段录屏拼接，含音频）+ `README.md`（7 段逐条说明 + 技术底座 + 怎么跑）。**为什么只有 2 个文件**：老师要的是「可执行文件收集」，视频+说明最直观；完整源码在 git 仓库里。**注意**：Gitea 的 `/archive/master.zip` 返回 HTML（不是 zip），所以 zip 是本地浅克隆 + zipfile 打包生成的。

---

## 7. 已知问题与纪律（15 点）

### 7.1 P0 历史：生产 DB 损坏与恢复
最严重的一次：agent 直接写生产 `data/douyin.db`（380,928 → 696,320 字节），触发 `SQLITE_CORRUPT(11): database disk image is malformed`。**恢复步骤**（已演练过）：① 删 `douyin.db-wal`/`douyin.db-shm`（WAL 不一致，必须删）；② 恢复最近备份（`/var/tmp/douyin-backup-*.db`）；③ 重放 `seed_comments_real.py --apply`（幂等）；④ `PRAGMA integrity_check` 应为 `ok`。**纪律**：agent 永远不许直接写 `data/douyin.db`；需要改数据走隔离实例或 API。

### 7.2 P1 未修：被封禁用户内容仍可见
H55 发现、至今未修：BanGate（`handlers.cpp:1827`）只在 token 层拦截（封禁后旧 token 失效、不能登录），但**内容层没过滤**——被封禁用户已发布的视频/评论仍在 feed/详情/评论列表可见（200）。正确修法：`ListFeed`/`GetVideo`/`ListComments` 等查询 join `users.status` 过滤，或在 DAO 层统一加 `status='active'`。**接手后如果要修，先补测试**（封禁→feed 不含→详情 404→评论不含）。

### 7.3 并行 agent：每 agent 独立 build 目录，禁止共用 `.build-gmp`
多个 agent 同时 `cmake -S . -B .build-gmp` 会重新 configure，可能把主 target 的二进制清掉（实测：douyin 二进制被清，`restart_stack.sh` 报 `STACK FAIL`，生产 502）。**规则**：父 agent 独占 `.build-gmp`；子 agent 用 `.build-<name>`（如 `.build-demo-mcp`）；demo 的 `CMakeLists.txt` 支持独立 configure，优先用独立的。

### 7.4 文件所有权：派单必须写明「可改 / 只读 / 禁止」
每个 subagent 的 prompt 必须写清：**可改**（精确路径，如 `demo/01-gmp/**`）、**只读**（`src/**`、`include/**`、`user/**`）、**禁止**（他人正在改的文件）。共享文件（根 `CMakeLists.txt`、公共头 `error.hpp`/`reflect.hpp`）**同一时刻只允许 1 个 agent 改**；多个 agent 需要注册测试时，由父 agent 统一改一次，子 agent 只提交测试源文件。发现冲突**立即上报**，不许「先改我的，他再合并」。

### 7.5 端口隔离：每 agent 独占端口段
并行 agent 的端口必须隔离：demo 用 **30301–30306**；douyin 生产 **30080**、debug **39115**；gmp_demo **30200/30201**；隔离测试实例 **30196–30199**。**禁止复用**：两个 agent 抢同一个端口，后起的会 `bind` 失败或连到别人的服务，验证结果全是假的（曾发生过「被测的是旧实例」）。**排查**：`ss -ltnp | grep <port>` 看是谁占的。

### 7.6 不中断写代码的 agent：先等交付再派审查
用户明确批评过一次：我为了给审查 agent 腾目录，**中断了 5 个正在写 demo 的 agent**，它们的进度被浪费。**正确做法**：等编写 agent 自己完成（或主动上报阻塞）再派审查；同一目录同一时刻只允许一个 agent 写；需要换人时先 `send_message` 让原 agent 收尾并提交，再派新人。**这条已写进用户级 AGENTS.md 的教训清单**。

### 7.7 生产禁区：不碰 DB、不 kill 30080、不 `pkill -x`
agent 的三条红线：① **不许直接写 `data/douyin.db`**（见 7.1）；② **不许 kill/重启 30080**（douyin 主进程，重启只能由父 agent 用 `restart_stack.sh`）；③ **不许 `pkill -x`**（会误杀同名进程）。需要验证时用隔离实例（30196–30199）或只读端点（healthz/`/debug/*`）。

### 7.8 30000/30002 是别人的，永远不杀
服务器上的 `30000`（turnserver）与 `30002`（relayd）属于别人的项目，**永远不要 kill、不要占用、不要改配置**。douyin 只用 `30001`（公网入口）与 `30003`（TCP ICE）。**排查端口冲突时**，先 `ss -ltnp` 看清 PID 与进程名，确认是自己的再动。

### 7.9 超时纪律：80% 时间点主动汇报，连续 2 次失败换方案
子 agent 跑长任务时，应在**时间预算的 80% 处**主动汇报「做到哪、还差什么」，不要把半成品藏到超时。同一个方案**连续失败 2 次就必须换方案**（三击规则：第 3 次不许重试原方案）。**发现阻塞立即上报**，不要硬扛——硬扛的代价是父 agent 以为在推进，最后一起爆。

### 7.10 汇报格式：完成/部分完成/阻塞三选一 + 证据
每个子 agent 的汇报必须包含：结论（**完成 / 部分完成 / 阻塞**，三选一，必须明确）、变更（文件清单 + 行数）、验证（命令 + 输出数字）、未做（清单 + 理由）、下一步（一个具体动作）。**禁止**「大概做完了」「应该没问题」；每个结论带 `file:line` 或命令+数字或 commit hash。

### 7.11 禁止空转：每轮必须有工具调用或文件改动
禁止「执行。快。省 token」「时间 XX:XX——执行」这类无内容输出；每轮必须有**工具调用**或**文件改动**或**新结论**。连续 3 轮零进展就停下来报告阻塞，不要用「再试一次」「继续检查」续命。**这条是为了防止长任务里的自循环**（曾发生过连续 40+ 轮空转）。

### 7.12 验证真实性：「重启了」≠「生效了」
改代码后必须确认进程加载的是**新二进制**：比 `mtime`（目标文件 > 源文件）、看 `/proc/<pid>/exe`（是不是新路径）、或让程序打印版本号。**曾发生**：重启了服务但二进制没重编，验证的是旧逻辑，结论全错。**构建产物新鲜度**：有 stamp/freshness 脚本的先跑；没有就手动 `touch` 源文件强制重编。

### 7.13 视频规范：1920×1080、`-r 25`、每段 ≥20 秒
演示视频的硬规范：**1920×1080**、`viewport` **必须等于** `record_video_size`（否则 Playwright 不缩放、留灰边）、`device_scale_factor=2`（2x 渲染，文字有灰度）、**`-r 25`**（源 webm 固定 25fps，补 30 会卡）、4M ABR、**每段 ≥20 秒**、抽帧无灰边。**踩过的坑**：`-r 30` 补帧导致播放卡顿；`viewport 1280×720 + record 1920×1080` 导致页面只占左上角、右侧灰边；`Ctrl+Equal` 在 headless 里不生效（改用 1280×720 录制 + lanczos 放大）。

### 7.14 桌面录制：会抢用户鼠标键盘，先问再操作
用 `pyautogui` 做桌面录制会**真的移动鼠标、敲键盘**，会打断用户正在做的事（曾录到用户自己的 douyin 页面、还关了用户的浏览器）。**规则**：用户在场时**必须先问**「能不能占用桌面 5–10 分钟」；得到明确同意后再操作；录完立刻恢复（关掉自己开的窗口）。**更稳的做法**：用 Playwright 录网页（不碰桌面），只有必须展示「编辑器 UI + 编译」时才用桌面录制。

### 7.15 凭据：不落盘（不写仓库/台账/commit）
用户提供的 git.wpsit.cn 凭据（用户名 + 密码）**不许写入**：仓库文件、commit message、台账、脚本、日志。**用法**：临时脚本内嵌（用完删）、或 `git -c credential.helper=` 传 URL（`https://user:pass@host/repo.git`，不落 `.git/config`）。**注意**：`ps aux` 能看到进程参数里的密码，所以用完立刻清 shell 历史/临时文件。

---

## 8. 回复格式标准与自由（10 点）

### 8.1 状态块（首选格式）：已完成 / 新增 / 下一步
每轮实质性回复用三行：**已完成**（本轮产出，或「无」）、**新增**（本轮新增的事实/证据，没有就写「无」）、**下一步**（一个具体动作或一个具体问题，不能是「继续推进」这类空话）。**示例**：`已完成：demo06 验收（111/0）` / `新增：SQLite 索引 2.49x、KV compaction 5 次` / `下一步：跑 demo05 的 verify_demo05.py`。**为什么**：让用户 3 秒内知道「你干了啥、有没有新东西、接下来干嘛」。

### 8.2 交付报告（8 字段）：任务 @ HEAD / 结论 / 变更 / 验证 / 变异 / 未做 / 风险与回滚 / 下一步
子 agent 的正式交付报告必须 8 字段齐全：**任务**（module @ HEAD commit）、**结论**（完成/部分完成/阻塞）、**变更**（文件清单 + 行数 + 关键 diff 摘要）、**验证**（命令 + 输出数字）、**变异**（改坏→红→还原→绿；无则写理由）、**未做**（清单 + 每条理由）、**风险与回滚**（影响面 + 回滚方式）、**下一步**（一个具体动作）。

### 8.3 数字必须可复算：给命令与输出，不只给结论
报告里的每个数字都要能复算：写 `python3 scripts/verify_demo06.py → checks=111 failures=0`，而不是「验证通过」；写 `runnable_total 0→56`，而不是「并发起来了」。**性能数字**额外给环境（WSL2/Windows）、绑核、轮数、中位、CV。**用户会抽查**：抽查到数字对不上，整份报告的可信度归零。

### 8.4 保留自由：可加表格/截图/mermaid/命令块，但不能删验证与未做项
8.1/8.2 是**最小集**，不是模板枷锁。可以加：表格（对比）、截图（UI 证据）、mermaid（架构图）、命令块（复现步骤）、代码片段（关键 diff）。**唯一不能删的**：**验证证据**与**未做项**——这两样是「可信」的根基。**风格自由**：简洁或详细都行，但别写「应该」「大概」「基本」。

### 8.5 简洁：默认 ≤25 行，用户嫌啰嗦时先给一个数
默认回复控制在 25 行以内（表格不算行数）；用户要细节时再展开。**如果用户明确嫌啰嗦**（如「给一个具体的占比」），**第一句就给数字/结论**，再跟一句口径说明，不要先铺垫三段分析。**教训**：我曾对「go2cpp 占比」这个问题连续三次改口径（87.6% → 多重比较 → 大概 80%），用户直接说「你的思考过程已经开始循环了」——**第一次就把口径和数字说清**，比反复修正更省事。

### 8.6 中文：思考与汇报一律简体中文
思考过程（reasoning）与所有汇报**一律简体中文**；代码、路径、标识符、API 名、专有名词保留原文。**子 agent 也必须靠 prompt 显式传达**这句：「思考过程（reasoning）与所有汇报必须使用简体中文，禁止用英文思考。」——子 agent 不继承父 agent 的规则文件，漏了这句就等于允许它用英文思考。

### 8.7 不辩解：被指出问题时「承认→修→给证据」
用户指出问题时，**不要辩解、不要解释「我以为」**：先承认（「你说得对，XX 是我的问题」），再说怎么修（具体动作），最后给证据（修完的验证数字）。**反例**：「这不是 bug，是因为……」——即使真的是误解，也先确认用户看到的现象，再解释。

### 8.8 不夸大：外部件不算 go2cpp 能力，占比要说清口径
MediaMTX（Go）、SQLite（C 库）、原生 JS 前端、SSH 隧道——这些**都不算 go2cpp 的能力**。说「douyin 证明了 go2cpp」时，必须限定范围：**后端 HTTP/并发/存储接入/可观测是 go2cpp，媒体与前端不是**。占比要给口径（代码量 87.6% / 能力面 4/6 / 运行时 100%），**不能只挑一个好看的数字**。

### 8.9 失败即失败：未跑通就写「未跑通 + 原因 + 下一步」
没跑通的就写清楚：哪一步、报什么错、试过什么、下一步打算怎么改。**禁止**把失败写成通过、把「部分完成」写成「完成」、把「没测」写成「应该没问题」。**交接时尤其重要**：新 agent 会按你写的「未做项」继续，你写漏一个坑，他就多踩一次。

### 8.10 交接时：写 `99-handoff.md`，用 `subagent` 不用 `subagent_fork`
如果你也要交接：写 `docs/longrun/99-handoff.md`（同本文格式：方面 + 引导点 + 每点 ≥100 字 + 索引），更新 HEAD 与差异；**用 `subagent`（全新上下文）而不是 `subagent_fork`**——`subagent_fork` 会把你的完整对话（含你的坏习惯/循环输出）喂给子 agent，它可能模仿。**交接后你沉默**：不再调工具、不再输出，直到用户或新 agent 明确叫你回来。

---

## 附：96 个引导点索引

| 节 | 范围 | 数量 |
|---|---|---|
| 0 | 0.1–0.6 | 6 |
| 1 | 1.1–1.10 | 10 |
| 2 | 2.1–2.25 | 25 |
| 3 | 3.1–3.15 | 15 |
| 4 | 4.1–4.10 | 10 |
| 5 | 5.1–5.15 | 15 |
| 6 | 6.1–6.12 | 12 |
| 7 | 7.1–7.15 | 15 |
| 8 | 8.1–8.10 | 10 |
| **合计** | | **96**（≥40，≤100） |

> 最后更新：2026-12-05，HEAD `8c18e80d`（feat/isolated）。
> 维护者：当前 agent。下一任交接时请更新 HEAD 与差异，并保持「每点 ≥100 字」的密度。

