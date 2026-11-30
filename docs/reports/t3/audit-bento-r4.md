# bento D 阶段审查 r4（37 TU 收口）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）
> 基线：`feat/isolated` @ `f16e4dd`。范围 `src/bento/**` 44 cpp；r1/r2/r3 已深读 6 cpp（http_server/ws_server/protocol/relay/peer_hub/session_table）+ `error/bridge.hpp` + app 索引。本表覆盖其余 **38 个 cpp**（任务口径 37，差 1 为 r1「app/* 索引」计数差，全部列入不漏）。
> 方法：全文件 grep 危险原语（memcpy/reinterpret_cast/resize/atoi/stoi/substr/`data()+偏移`/`<=` 循环）+ 逐文件抽读 1–2 个安全关键函数（解析、认证、分片、锁与回调派发）。**非字面逐行**：link/channel/crypto/omni_server 仅抽读关键路径，P1=0 不外推到未读分支。

| 文件 | 行 | 结论 | P | file:line |
|---|---|---|---|---|
| app/backup.cpp | 1091 | 抽读 curl 配置/响应头/SHA 校验；长度上限齐全 | P3 | :330 外部 curl 依赖 |
| app/capability.cpp | 826 | 抽读 rlimit 探测；只读、失败降级明确 | — | — |
| app/fetch.cpp | 2011 | 抽读 URL/重定向/路径规范化；端口与长度校验 | — | — |
| app/file_browser.cpp | 992 | 路径分段拒绝 `..`/控制字符；O_EXCL+NOFOLLOW 原子发布 | — | :378 |
| app/session.cpp | 1293 | 抽读帧处理/断点续写；下标均有长度前置 | — | :641 |
| app/zip.cpp | 1236 | EOCD/中央目录/本地头逐项边界 + 名字校验，无 zip-slip | — | :166 |
| error/error.cpp | 446 | 释放队列 TLS；P3 见右 | P3 | :84 fallback 竞争；:264 链未防环 |
| error/mapping.cpp | 273 | 纯映射，无边界问题 | — | — |
| error/registry.cpp | 249 | 插入失败回滚；deque 引用稳定 | — | :96 |
| net/backoff.cpp | 84 | shift≤32、抖动区间采样正确 | — | — |
| net/bandwidth.cpp | 134 | 时钟回退/窗口裁剪正确 | — | — |
| net/bwe_gcc.cpp | 517 | 仅结构扫描（0 memcpy/reint），未逐行 | P3 | — |
| net/channel.cpp | 2439 | 分片上限 `kMaxStreamFragments`+末片规则；抽读 | — | :176 |
| net/coap.cpp | 976 | 选项 delta/length/token 全部上界；无越界 | — | :124 |
| net/command.cpp | 897 | 帧编解码含长度表/总长/NUL 校验；编码有上限 | — | :148 |
| net/congestion.cpp | 958 | 抽读 Reno；除法均有 `max(...,1)` | — | :742 |
| net/crypto.cpp | 2471 | 抽读握手编解码/AEAD/KDF；边界齐全；SIMD 未审 | P3 | :2108 |
| net/fec.cpp | 466 | 分片长度与 `m_max_len` 校验；无越界 | — | :272 |
| net/file_transfer.cpp | 984 | 相对路径拒绝 `../`/控制字符/盘符 | — | :126 |
| net/frame.cpp | 425 | 32 位溢出防护 + bad_alloc 转状态码；CRC 顺序正确 | P3 | :348 缓冲无显式上限 |
| net/heartbeat.cpp | 106 | 时钟回退夹 0；回调先置状态 | — | :272 |
| net/keystore.cpp | 648 | 文件大小/权限/短读校验，内容清零 | — | :455 |
| net/link.cpp | 3695 | 抽读 HandleFrame 安全边界、事件锁外派发；其余分支未逐行 | P3 | :2246 |
| net/link_server.cpp | 594 | 回调锁外；Teardown CAS 幂等 | — | :440 |
| net/memory_transport.cpp | 286 | 分块队列正确；**写无字节上限（P2-1，已修 2026-11-28：默认 4 MiB + `kQueueFull`）** | **P2（已修）** | :218 |
| net/mqtt.cpp | 1380 | VLQ/长度/token 边界；P3 非安全问题见右 | P3 | :827 erase O(n) |
| net/omni_server.cpp | 1568 | 反压/每连接锁/统计；抽读 | — | :885 |
| net/pairing.cpp | 723 | 哈希非密码学用途已声明；Dispatch 无锁 | — | :264 |
| net/relation.cpp | 53 | pending 上限 + 先摘出再回调 | — | :349 |
| net/session_control.cpp | 592 | 状态机/审计正确；**持锁调策略回调（P2-2，已修 2026-11-28：thread_local 重入检测）** | **P2（已修）** | :437 |
| net/socks5.cpp | 1315 | 各 ATYP 边界检查；失败回复不泄漏地址 | — | :400 |
| net/tcp_proxy.cpp | 626 | 仅结构扫描（sockaddr 转换），未逐行 | P3 | — |
| net/tcp_transport.cpp | 648 | 仅结构扫描，未逐行 | P3 | — |
| net/token_pairing.cpp | 255 | 槽位/过期/回收正确 | P3 | :152 非常量时间比较 |
| net/transport.cpp | 126 | ReadFull/WriteFull 防 0 字节死循环与派生类违约 | — | :445 |
| net/udp_batch.cpp | 457 | recvmmsg 长度 clamp、批量有界 | — | :446 |
| net/udp_transport.cpp | 732 | 族回退/超时/EINTR；抽读 | — | :518 |
| net/x25519.cpp | 307 | 常数时间 ladder、clamp、清零、全零拒绝 | — | :293 |

## 汇总
- **P0=0；P1=0**（38 个未深读 cpp，抽读范围内）；**P2=2（均已修，2026-11-28）；P3=6**。
- P2-1 `memory_transport.cpp:218-243`：`Write` 直接 `AppendBytes`，无队列字节上限；慢消费者可让内存无界增长（背压只靠 TCP 语义，Memory 传输无）。**【已修 2026-11-28（C50）】** 实际实现：`SharedState` 每方向未读字节计数 + `max_queued_bytes`（默认 4 MiB、`CreatePair(n)` 可配置、0=不限制），超限返回 `Result{Code::kQueueFull, ENOBUFS, 0}`（整次拒绝、不阻塞、不丢数据）；`bento_transport` 1045 checks / 0 failures，变异（去上限）≥8 条断言红。
- P2-2 `session_control.cpp:437`：`RequestControl` 持 `m_mutex` 调 `m_policy->Decide`；`session_control.hpp:48` 已声明「策略不得回调本类」，但无运行时防护，回调重入即死锁。**【已修 2026-11-28（C51）】** 采用轻量方案：`thread_local` 记录 `Decide` 所属实例 + `PolicyDecideScope`；所有公开入口先查重入，命中返回安全默认值（false/kNone/空快照），`Decide` 返回后检测到重入则本次请求拒绝；`bento_test_session_control` 53559 checks / 0 failures，变异（去重入拒绝）7 条断言红。
- P3：error.cpp:84 OOM fallback 静态队列多线程竞争；error.cpp:264 cause 链无环检测；token_pairing.cpp:152 bearer 比较非常量时间；frame.cpp:348 解码缓冲无显式上限（受 payload/协议约束）；mqtt.cpp:827 `erase` O(n)；link/channel/crypto/bwe_gcc/tcp_* 仅抽读/扫描（非缺陷，是覆盖边界）。

## 验证（抽查 3 条，可复跑）
- `grep -n "frag_count > kMaxStreamFragments" src/bento/net/channel.cpp` → `:176` 命中（分片上限存在）。
- `sed -n '2240,2252p' src/bento/net/link.cpp` → 事件 `swap` 后锁作用域结束，回调在锁外（`link.hpp:529` 一致）。
- `grep -n "next_number > kCoapMaxOptionNumber" src/bento/net/coap.cpp` → `:124` 命中（选项号上界）。

## 未做 / 风险
- 未字面逐行：link.cpp 视频/ABR/迁移分支、channel.cpp 大帧/视频路径、crypto.cpp SIMD 变体、tcp_proxy/tcp_transport/bwe_gcc 仅 grep。**bento 的 P1=0 不能外推到这些分支**；要全模块结论需再排一轮定向审查。
- 未跑 ctest/bench（只读审查，未构建）。
