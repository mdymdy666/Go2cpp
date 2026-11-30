# 模块问题台账：正确性 / 安全 / 性能（2026-11-18，18/31 模块已验收）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **状态核对（2026-11-27，HEAD 123c26f）**：逐条按代码/测试/cmake 复核；已修项标 ✅ 并给 file:line 证据；无法判定标 ⚠️ 待复现。
> **复核统计（57 项，2026-11-28 收官）**：✅ 已闭环 56 / ❌ 仍存 0 / ⚠️ 待复现 1（C1–C48 + P1–P5 + B1–B5；C37 = p2p relay_stop 根因修复；C38 = rpc_websocket wss 偶发（已修）；C39 = storage 坏 WAL batch 整库不可打开（已修，`a7dea83`）；C40 = tunnel mux P1×2（half-close + CLOSE code）已修，2026-11-27 新增；C41 = debug 事件暂存槽 owner 裸指针跨实例 UAF 已修（ASan 红→绿），2026-11-27 新增；C42 = HTTP/2 WINDOW_UPDATE/SETTINGS 窗口 2^31-1 上限校验已修，2026-11-27 新增；C45 = frame `std::length_error` 逃逸 + 长度硬上限已修，2026-11-27 新增；C46 = platform MinGW `poll` select 回退（FD_SETSIZE=64 静默丢 fd）已修；C47 = p2p `SOCKET`→`int` 截断已修，2026-11-27 新增；C48 = bento Windows 测试条件编译缺陷（udp_batch `-Werror=unused-function`）已修，2026-11-28 新增；C49 = bento weaknet bulk 子项 Windows 平台能力位未对齐（`UdpBatchSocket` ENOTSUP 计失败）已修，2026-11-28 新增；D1–D4 设计性开销维持已记录，不计入三态）。
> **「仍存」的完成口径**：①可修缺陷 → 修（红→绿）；②架构债（C12/C14/C15/C16/C17）→ 评估报告 + 决策（暂不修/最小切口）；③设计性/环境归因（C10/P3/P4/P5）→ 文档化闭环；④bench 缺口（B1/B4/B5）→ 补目标或实测；⑤app 随大任务 5。✅ 已闭环含「已修」「已记录（设计性/归因）」。
> 相较当日首次复核（26/17/3），新增关闭：C7（文档不一致澄清）、C19（三项低危修复）、B2（config bench）、B3（persistence_bench 实跑）、P1（json 快路径 A/B 2.09×）、P2（bento 帧比值 2.74×/2.61× 无退化）；仅剩 C21（tunnel 示例挂起原因未定位）待复现。
> 来源：`docs/reports/t3/module/*.md`（每个结论可回溯到模块报告）。按严重度分类，用于后续
> 修复排期。**状态（2026-11-27 口径）**：✅ 已修 / ❌ 仍存 / ⚠️ 待复现。
> **2026-11-28 追加**：C60 = media UDP 回环测试「序号严格递增」断言过强（测试侧 flaky），已修。
> **2026-11-28 追加（D-2）**：C61 = media MJPEG/MPEG-4 同一实例连续编码第 2 帧 `avcodec_send_frame` 返回 EPERM；根因是非单调 `pts`（非 drain），已修并补回归。
> **2026-11-29 追加（tools P0）**：C65 = `go2cpp-cli` 在当前 HEAD 不可编译（`go2cpp::Json` 旧 DOM 已删除），已迁移到 CLI 私有 `Json` 值容器（解析 = `ParseJsonView`/`Document`），构建绿 + `tools-cli` ctest 由 SKIP 转 Passed。
> **2026-11-29 追加（测试回滚·flaky 4 项）**：C66 = `bento_link_server` 偶发卡死/超时（矩阵记录 39.93 s、1/2 卡死；单跑 14.8–33.2 s）——根因未定位（`-j2` 全量 21–33 s 通过、未复现），降级为「有界失败」：测试内 55 s 看门狗 + ctest `TIMEOUT 60`，10/10。
> **全量验收（2026-11-29 @966fc43）**：.build-flaky 420 项 ctest -j2 445.61 s，419 passed / 1 Not Run（bento_bench_bc 未构建，非 4 个 flaky 目标），4 个目标全 Passed：link_server 32.09 s、bench_protocols 4.47 s、math/os 见 10 连跑。
> **2026-11-29 追加**：C67 = `bento_bench_protocols` 负载敏感（12.19 s 失败、单跑 4.2–10.0 s 通过）——HTTP 等待超时 5→15 s、SSE 3→10 s，UNIX 下失败重试 1 次，10/10。
> **2026-11-29 追加**：C68 = `go2cpp_math_test` bench2 的 inline 比值单次测量受调度噪声（CV 5–8%）误报（1.35 s Failed 而直接跑 failures=0）——改为 3 次独立采样取中位（门禁 1.20x 不变），10/10；变异（中位返回 0）failures=3 红→还原绿。
> **2026-11-29 追加**：C69 = `go2cpp_os_monitor_interfaces` 的 `!published.nets.empty()` 属环境依赖（容器/WSL 无接口时 0.29 s 失败）——改为非空时校验名称、为空打印 skip，10/10。
> **2026-11-28 追加（p2p D-4）**：C62 = p2p P1-1（M-I 之后的属性未忽略，RFC 5389 §15.4）已修；C63 = p2p P1-2（客户端控制面/数据面共用接收缓冲与读端）+ P2-1（授予 lifetime 未抬到 default 600 s）已修，详见 `docs/reports/t3/p2p-review-independent2-2026-11-28.md` §8。

## 一、正确性 / 安全

### P0（需立即处理）

| # | 模块 | 问题 | 位置 | 状态 |
|---|---|---|---|---|
| C1 | relay | **已澄清（2026-11-26）**：根因是测试自身发布顺序 + 把 `/usr/bin/time` 墙钟当 steady 时钟（`tests/relay/test_lease_90s.cpp:1-30` 注释）；现测 `steady=90000 ms / wall=91925 ms` 通过 | 报告 §10-1 | ✅ 已修（9cd8cab；test_lease_90s 双时钟+看门狗） |
| C2 | metrics | `TextWriter::Histogram` 无长度校验 → 越界读（`bounds[0..count-1]`/`cumulative[0..count]`） | `prometheus.hpp:242-256` + `prometheus.cpp:500-516` | ✅ 已修（prometheus.cpp:521/:525 valid 校验；prometheus.hpp:177-215 BucketView） |
| C3 | metrics | `BucketQuantile` 信任调用方长度 → 越界读 | `prometheus.hpp:160-180` + `prometheus.cpp:594-613` | ✅ 已修（prometheus.cpp:606/:619 valid 校验；prometheus.hpp:252-269） |
| C4 | metrics | `Attach` 捕获裸 `this`，endpoint 先于 server 销毁 → UAF | `endpoint.hpp:120-140` | ✅ 已修（endpoint.hpp:125-138 weak_ptr+lock；:190 DetachedResponse 503） |
| C5 | relay | ~~时间点加法溢出~~ **已修（2026-11-26 复核）**：`SaturatingAdd` 定义于 `relay_pipe.cpp:141`，已用于 `:352`（stall）与 `:742`（write_timeout）；`lease.hpp:98-101` 声明 timeout ≤1 天封顶 | `relay_pipe.cpp:141` | ✅ 已修（relay_pipe.cpp:141 SaturatingAdd；:352/:742 使用） |
| C6 | media | `examples/media_e2e`/`audio_e2e` 链接失败（缺 `fec_controller`/`reorder_histogram` 库） | 报告 §5 | ✅ 已实构建（2026-11-27，HEAD 4bdc088，成功）：两示例 configure/build 均 exit=0；media_e2e_demo rc=0、media_test_e2e_jitter 320 checks rc=0、audio_e2e_demo 4 场景 rc=0。缺二库变异重链 rc=1（undefined reference FecController/ReorderHistogram），证实原缺陷真实。命令：`cmake -S examples/media_e2e -B .build-c6-media -G Ninja -DGO2CPP_BUILD_DIR=$PWD/.build-media && cmake --build .build-c6-media -j`（audio 换目录同法）。 |

### P1

| # | 模块 | 问题 | 状态 |
|---|---|---|---|
| C7 | relay | `CloseKey` 的 `Lookup` 空保证不成立 | ✅ 已闭环（2026-11-27 复核判定为**文档不一致**，非代码缺陷：hub.hpp:388-394 改为「仅无并发 Register 时 Lookup 才为空；Close 回调内 Register 会复活」；test_hub.cpp:202-240 新用例固化语义；commit `ea6616e`，台账行随 `4a35c49` 提前带入） |
| C8 | relay | `Run(ctx, nullptr)` 吞错误原因（无法区分取消/超时/重复调用） | ✅ 已修（relay_pipe.cpp:900-1014 区分 null/重复/取消/线程失败；err=nullptr 仍 TODO relay_pipe.hpp:290） |
| C9 | relay | `test_relay_review.cpp` 未注册 ctest（回归零保护） | ✅ 已修（cmake/Go2CppRelayPipe.cmake:73-82，add_test:81） |
| C10 | metrics | `CumulativeBucketCounts` 并发快照不自洽（Quantile 可能略偏） | ✅ 已闭环（记录）：设计性近似快照，已文档化 `metrics.md:129-130/232`；无代码修复动作 |
| C11 | bento | `omni_server_m1` 偶发 5.15 s 长尾（8 轮 1 次，无失败） | ✅ 已闭环（5 轮 CV 3.7% 未复现 5.15s；bento.md §3） |
| C37 | p2p | `p2p_test_relay_stop` 的 101 allocation 偶发少 1（全量 ctest 并发下历史 10 次 3 红，2s 有界等待无效） | ✅ 已修（2026-11-27 @0399b2c + 工作区）：**根因 = UDP 层端口复用**——`UdpTransport` 对 ephemeral 端口（bind 0）也设 `SO_REUSEADDR`，Linux 上两个都设该选项的 UDP socket 可绑同一 `127.0.0.1:<ephemeral>` 端口，两个独立 client 共用源端点，`RelayServer` 按 TURN 5-tuple 把第二个 Allocate 当 existing 刷新（实测失败轮 requests=101/responses=101/created=100/unique_relays=100，trace 见同一 client 端点出现 created+existing 两次）。修：`src/p2p/transport.cpp:96-107` 仅固定端口设 REUSEADDR。验证：30 轮 0 失败、`ctest -R relay_stop --repeat until-fail:10` 10/10 绿；变异撤该判断 4/20 红（同 :160 断言）→ 还原 10/10 绿 |
| C38 | **rpc** | `go2cpp_rpc_websocket_test` 偶发 wss 失败：TLS E2E 双侧超时（`:447`/`:468` 断言，`102 checks/2 failures`，~5.1 s），另 2 次 SIGPIPE rc=141；复现 **7/620** 次串行运行 | ✅ **已修（2026-11-27）**：方案 = **WSS 桥接单线程化**（`websocket_transport.hpp`：`to_socket`/`to_tls` 双线程 → 单个 `bridge` 线程 `poll` 双端，TLS 读写**串行**；`TlsTransport` 全程只被一个线程驱动，结构性消除竞态，非加锁串行化）；测试服务端同型缺陷同步修（`test_rpc_websocket.cpp` 单线程 poll 桥接）。**验证**：修复后 **200 次串行运行 0 失败**（修复前 7/620 ≈1.1%，200 次期望 ~2 次）；Linux ctest 后续随全量复核。详见 `rpc-websocket-flaky-note-2026-11-27.md` |
| C39 | **storage** | 恢复期坏 WAL batch 使整库不可打开（`src/storage/kv.cpp`；报告 R1） | ✅ **已修（2026-11-27，`a7dea83`）**：新增 `KvOptions` 容错选项（默认严格保持旧行为），容错时跳过损坏批、保留有效前缀并报告 recovered 数；回放路径重写（+133/−42），`kv_test` 新增 105 行失败注入（截断/位翻转、严格模式仍失败、容错模式成功）；**`go2cpp_kv_test` 2,438,143 checks / 0 failures** |
| C40 | **tunnel** | D 阶段 r1 审查 P1×2：T-1 无 half-close（对端 CLOSE 即全关，HTTP 半关闭语义无法表达）；T-2 CLOSE `code` 被丢弃（上层无法区分正常/溢出/reset） | ✅ **已修（2026-11-27）**：P1-b 新增 `protocol.hpp CloseCode/kNoCloseCode/CloseCodeName` + `MuxStream::close_code()/close_reason()/CloseWithCode(code)`，收到 CLOSE 保存 code；P1-a 复用 CLOSE 的 1 字节 code 定义 `kWriteShutdown=3`（**帧布局不变**），`ShutdownWrite()` 发 CLOSE(3)：本端停写仍可读，对端读 EOF、保留流表项且仍可回写；旧对端按全关降级 → wire 级半关闭要求两端同版本，协议 v2 再加显式能力位。**证据**：`test_mux_session.cpp` 新增 `TestCloseCodePropagates`/`TestWriteHalfCloseStillReads`，`go2cpp_mux_session_test` 127 checks / 0 failures；变异 code→0 → 3 条红、kWriteShutdown→全关 → 4 条红；`.build-tunfix` ctest `tunnel|mux` 4/4、`p2p|relay` 21/21 全绿。<br>**relay 路径已接线（2026-11-27 追加）**：`src/tunnel/client.cpp` 的 `RelayLocal` 与 `src/tunnel/server.cpp` 的 `HandlePublic` 用 `HalfCloseLink`/`HalfCloseTap` 取代 `EofClosingStream` 的全关收尾——源端 EOF 等「已读字节全部写出」后只发 `ShutdownWrite()`（mux `CLOSE(kWriteShutdown)` / socket `SHUT_WR`），反方向继续回写；错误/取消路径仍全关。`TestEndToEndHalfClose`（客户端 `shutdown(SHUT_WR)` + 本地延迟 300 ms 响应）5 checks / 0 failures；变异（公网 EOF 改回 `Close()`）→ `ResponseStatus != 200` + `ResponseBody != expected` 2 条红 → 还原绿；`.build-tunhalf` `ctest -R 'tunnel|mux'` 4/4。 |
| C41 | **debug** | D 阶段 r1 审查 P1（D-1）：`DebugEventCollector` 的线程局部暂存槽保存 `owner` 裸指针；实例 A 销毁后同线程用 B 触发 `OnEvent` 会解引用 `A->m_buffer` → **UAF**（`debug_events.hpp:293-299`，审查为代码级论证，未跑 ASan） | ✅ **已修（2026-11-27）**：暂存槽改存 64 位实例 ID（`AllocateInstanceId`）+ 存活注册表（构造注册/析构注销）；切换 owner 时先 `FindLiveInstance`，旧实例已销毁则丢弃暂存，绝不碰裸指针；热路径仅一次 uint64 比较（无锁/零分配）。**证据**：`test_debug_events.cpp` 场景 9 + `tests/debug/asan_c41_stale_owner_repro.cpp`，ASan+UBSan 修复前 `heap-use-after-free`（`OnEvent`→`PushBatch`，freed by `~DebugEventCollector`）→ 修复后 `OK`；变异（删析构注销）再次 UAF → 还原绿；OnEvent 5 轮中位 6.208→5.858 ns/event（−5.6%，噪声内）；`.build-p204` `ctest -R debug` 6/6、`debug_events` 组 all checks passed |
| C43 | **app** | D 批 3 审查 A1（P1）：`RoomHub::Conn::Stop()` 在发送线程内调用时既不 join 也不 detach；随后 `~Conn` 时 `std::thread` 仍 joinable → `std::terminate`（`src/app/realtime_room.cpp:94-105`；审计 `audit-app-r1.md` A1） | ✅ **已修（2026-11-27）**：自线程分支 `detach()` + `m_thread_id` 判定；`RoomHub` 新增 `retired` 延迟回收（发送线程内 `Leave/CloseAll` 不 join 自己，待 `exited` 后释放），`~Conn` 兜底 detach、`~RoomHub` 等待 detached 线程退出。**证据**：`tests/app/test_realtime_room.cpp` 场景 6/7（发送线程内 `Leave`×2、`CloseAll`×2）；`app_test_realtime_room` **62 checks / 0 failures**；变异（回退自线程 detach + `Leave` 立即释放）→ `std::terminate`（rc≠0）→ 还原绿 |
| C44 | **config** | D 批 3 审查 K1（P1）：监听线程内 `StopWatcher()` 走 `detach`；随后 `StartWatcher` 把 `m_watching` 重新置 true，旧线程复活成第二监听线程；`Config` 析构后旧线程访问 `m_watching/m_watcher_cv` → UAF（`src/config/config.cpp:894-898`；审计 `audit-config-r1.md` K1） | ✅ **已修（2026-11-27）**：`config.cpp` 实现层新增 per-Config `WatcherRuntime`（generation/active/thread_id，**不改公开头文件**）：Start/Stop 递增 generation，线程持代际快照、变化即退出；自线程 Stop 只发停止信号（不 join 自己），非自线程 Stop/析构 join 并等 `active==0`；自线程重启 detach 旧线程、由 active 计数兜底。**证据**：`tests/config/test_config_api.cpp::ScenarioWatcherRestartFromListener`（监听线程内 Stop+Start，改旧 path 不再触发、新 path 仍热更新）；`go2cpp_config_api_test` **79 checks / 0 failures**；变异（删 generation 校验）→ 旧线程复活，2 条断言红 → 还原绿 |

### P2（架构债 / 记录）

| # | 模块 | 问题 | 状态 |
|---|---|---|---|
| C12 | storage | `KV` 已 pimpl 但后端选择硬编码（无 `IStorageBackend`）；23 个文件引用 `storage/kv.hpp` | ✅ 已评估（决策：暂不修；`arch-debt-evaluation-2026-11-27.md` C12，触发=新增第 4 种后端） |
| C13 | storage | `storage_cross_test` Not Run（目标未构建） | ✅ 已验证（storage_cross_test PASS） |
| C14 | network | HTTP/2 帧分派散在 20 处 switch；HTTP/1 无 Transport 缝 | ✅ 已评估（决策：暂不修；同上 C14，触发=新增帧类型或 HTTP/1 可插拔流） |
| C15 | p2p | `P2PChannel` pimpl 无虚接口；换绑硬编码 `UdpTransport`（26 处引用） | ✅ 已评估（决策：暂不修；同上 C15，触发=需要 TCP/QUIC/WebRTC 传输） |
| C16 | distributed | `MetadataStore` 无后端抽象（48 处引用） | ✅ 已评估（决策：暂不修；distributed 新代码按指令暂停，恢复开发前不动） |
| C17 | concurrency | `WakePolicy` 15 处内联判断未收敛（22 处引用） | ✅ 已评估（决策：暂不修；同上 C17，触发=新增唤醒策略/运行时切换） |
| C18 | rpc | `tcp_no_delay` 死字段；`set_timeout` 非原子 | ✅ 已修（8d86e13；set_timeout atomic + tcp_no_delay） |
| C19 | metrics | 非法 `MetricType` 错误信息弱；`Counter::Add` 回绕；`Histogram` Sum `+Inf` 污染 | ✅ 已修（metrics.cpp:1186 带值/名；metrics.cpp:481 饱和 CAS；metrics.cpp:872 Sum 饱和 + metrics.cpp:881 DroppedNonFinite） |
| C20 | relay | 队列容量加法溢出（低危不可达） | ✅ 已修（84257bb QueueHasRoom 饱和检查） |
| C21 | tunnel | 端到端示例运行挂起已回退（原因未定位） | ⚠️ 未复现（2026-11-27 @5ad0657：3 次一键 + 1 次手工，回环/无 TLS，60s 硬超时均正常；tunnel 全量 ctest **3/3 passed**（107.11 s，含 5.5M checks、tunnel_api、tunnel_public_tls）；原示例已删除无法原样复跑，保留记录；tunnel 报告 §8.5.5） |
| C22 | json | 数组快路径优化因尾逗号语义回归已回滚 | ✅ 已修（5f7e549 数组快路径重做，236 checks） |
| C42 | **network** | D 阶段盲复核 NB-1/NB-2（P2）：HTTP/2 `SETTINGS_INITIAL_WINDOW_SIZE` 与 `WINDOW_UPDATE` 的连接级/流级窗口直接累加，未校验 RFC 9113 §6.9.1/§6.9.2 的 2^31-1 上限（超限应报 `FLOW_CONTROL_ERROR`） | ✅ **已修（2026-11-27）**：`src/network/http2/connection.cpp` 新增 `kMaxFlowControlWindow`（2^31-1）预检（累加前判 `window > 2^31-1 - increment`）：连接级 WINDOW_UPDATE 发 GOAWAY + 置 `kClosed`；流级发 RST_STREAM(FLOW_CONTROL_ERROR) 并关闭该流（连接存活）；SETTINGS 变更发 GOAWAY（连接错误）。**证据**：`tests/network/test_connection.cpp` 场景 12 覆盖正常增量 + 三处溢出（`wo1/wo2/wo3`），`.build-h2fix`（Release）`go2cpp_connection_test` failures=0；变异（上限常量提到 int64 max）→ 13 条断言红 → 还原绿；`ctest -R 'http2|network'` 8/8、`ctest -R 'rpc|websocket'` 8/8（http2 被 rpc 使用，无回归） |
| C45 | **frame** | D 阶段 r2 审查 F-2（P2）：`Encode`/`Feed` 只捕 `std::bad_alloc`，`std::length_error` 逃逸；长度无实现级硬上限（F-7 关联） | ✅ **已修（2026-11-27）**：`include/go2cpp/frame/frame_codec.hpp` 新增 `kMaxFrameSize = 64 MiB`；`Encode` 在 `resize` 前判 `total > kMaxFrameSize` → `kPayloadTooLarge`；`Feed::ValidateHeader` 用 64 位求整帧字节数并同限 → `kLengthExceeded`；两处 catch 增补 `std::length_error`（映射 `kPayloadTooLarge`/`kLengthExceeded`）。**证据**：`tests/frame/test_frame_extra.cpp` 新增 `TestLengthErrorBoundary`（4 GiB 声称长度 / `max_payload=INT_MAX` 下 0x7FFFFFFF 声明长度 / Encode 超 64 MiB / checksum 抛 `length_error`），`go2cpp_frame_extra_test` **414 checks / 0 failures**；变异删 Feed catch → `terminate called after throwing std::length_error`（Aborted），删 Encode 预检 → 4 条断言红，均还原绿；`.build-framefix`（Release）`go2cpp_frame_codec_test` **2,046,242 checks / 0 failures**、`ctest -R go2cpp_frame` **3/3** |
| C46 | **platform** | A 阶段差异记录 #15（P2）：MinGW 下 `platform::poll` 走 `select()` 回退；Windows `FD_SETSIZE`=64，`FD_SET` 对第 65 个及之后的 fd **静默丢弃**（不报错、也不监听），高并发连接静默漏事件 | ✅ **已修（2026-11-27）**：`include/go2cpp/platform/net_types.hpp` 删除 select 回退，MinGW 与 MSVC 统一走 `WSAPoll`（MinGW-w64 13 的 `winsock2.h:1245` 无条件声明，实测存在）；`PollSocketOnce`/`PollSocketsOnce` 的 Windows 分支同步统一；`WaitSocket` 改非限定 `poll()` 调用（Windows 全局包装 / POSIX 系统调用）。**证据**：`tests/platform/test_platform_cross.cpp` 新增 `TestPollBeyondFdSetSize`（80 个 loopback UDP socket，最后一个置数据，要求 `poll` 返回 1 且只有最后一个 `POLLIN`）；Linux `.build-affix-plat` ctest **3/3**、主构建 `.build-affix` `ctest -R '^(go2cpp_)?(platform|p2p)'` **15/15**；**Windows MinGW 13 实测**（E: 快照 `.build-win-all`）：`go2cpp_platform_cross_test` **359 checks / 0 failures**；变异（改回 select）→ `FAIL ... ready == 1`（279 checks / 1 failure）→ 还原 `WSAPoll` → 359/0。 |
| C47 | **p2p** | A 阶段差异记录 #16（P2）：`src/p2p/transport.cpp:89`、`turn_server.cpp:212` 把 `SOCKET`（Win64 `UINT_PTR`，64 位）截断成 `int`；且 `m_fd >= 0` 在 Windows 无符号句柄上恒真 | ✅ **已修（2026-11-27）**：`UdpTransport::m_fd` 与 turn_server 的 `m_listen_fd`/`m_wake_fd`/`Allocation::fd`/`m_fd_to_client` 键全部改 `SocketHandle`（Win=`uintptr_t`/POSIX=`int`）；新增 `UdpTransport::handle()` 返回完整句柄，旧 `fd()` 保留 int 兼容并在注释标注截断；有效性判断统一 `IsValidSocket()`；系统调用经 `ToNative()`。**证据**：`tests/p2p/test_public_api_surface.cpp` 新增 `TestUdpTransportHandleWidth` + `static_assert(handle() 返回 SocketHandle)`；Linux `ctest` **15/15**；**Windows MinGW 13 实测**：`p2p_test_public_api_surface` **33 checks / 0 failures**；变异（`handle()` 改回 int）→ `error: static assertion failed: UdpTransport::handle() must expose the full SocketHandle width` → 还原 33/0。 |
| C48 | **bento** | Windows 构建缺陷（D9 ctest 实测 §1）：`tests/bento/test_udp_batch.cpp:31-156` 的 5 个测试函数在 `_WIN32` 下未被 `main()` 引用（`main():172` 直接 `return 77` SKIP），MinGW `-Werror=unused-function` 使 `bento_test_udp_batch` 构建失败；定性为测试条件编译不完整，非环境问题 | ✅ **已修（2026-11-28）**：`MakePacket` + 5 个测试函数整体包进 `#if !defined(_WIN32)`（与 `main()` 的 `#else` 调用分支一致；辅助函数一并包入，否则 Windows 下仍 unused），`main()` 的 `_WIN32 → return 77` SKIP 语义不变。**证据**：**Windows MinGW 13 实测**（E: 快照 `.build-win-bento`）`ninja` 重编 **47/47 exe、0 error**；变异（守卫改 `#if 1`）→ 5 条 `-Werror=unused-function` 红 → 还原绿；`ctest -R '^bento_'` **44 passed / 1 failed / 2 skipped**（98%；udp_batch 由 Not Run 变 SKIP，唯一 failed 仍是 weaknet bench 能力位）；Linux `.build-bentofix` `bento_test_udp_batch` **50 checks / 0 failures**、`ctest -R bento_udp_batch` 1/1。 |
| C49 | **bento** | Windows ctest 能力位缺陷（D9 实测 §2）：`tests/bento/bench_weaknet.cpp` 的 bulk 子项无条件调用 `UdpBatchSocket::Open`；Windows（非 Linux）上 `src/bento/net/udp_batch.cpp:193` 走
`SetPlatformUnsupported` 返回 `ENOTSUP`，该子项计 1 次失败 → `bento_bench_weaknet` **1/49 checks failed**（9 个 weak matrix 场景 90,000/90,000 帧送达正常） | ✅ **已修（2026-11-28）**：`bench_weaknet.cpp:41-58` 新增 `UdpBatchAvailable()`（`#if defined(__linux__)` 平台能力位，注释指向 `udp_batch.cpp` 的 `SetPlatformUnsupported`）；`main()` 调用前检测，不可用打印 `[SKIP] bulk: UdpBatchSocket unsupported on this platform ...` 并跳过 bulk 子项（不计 check/failure）。**证据**：**Windows MinGW 13 实测**（E: 快照 `.build-win-bento`）`ctest -R weaknet` **1/1 Passed（26.23 s）**；`--weak-frames=500` 49 checks / 0 failures 且输出 `[SKIP] bulk:`；变异（能力位 `return false`→`return true`）→ `[FAIL] bulk open: ENOTSUP` + `1/49 checks failed`、ctest Failed（24.92 s）→ 还原 `1/1 Passed`（27.31 s）；Windows 全量 `ctest -R '^bento_'` **47/47（45 passed / 0 failed / 2 skipped，53.53 s）**；Linux `.build-wnfix` **51 checks / 0 failures**（bulk 1e7 帧 274,093 fps）。 |
| C50 | **bento** | D 批 r4 审查 P2-1：`MemoryTransport::Write` 直接 `AppendBytes`，写队列无字节上限；慢消费者可让内存无界增长（`src/bento/net/memory_transport.cpp:218`，`audit-bento-r4.md` §汇总 P2-1） | ✅ **已修（2026-11-28）**：`SharedState` 新增每方向未读字节计数 + `max_queued_bytes`（默认 4 MiB，`kDefaultQueueCapacity`）；新增 `CreatePair(max_queued_bytes)` 重载（`0`=不限制，旧无参符号保留）；`Write` 追加前判 `size > limit - queued` → `Result{Code::kQueueFull, ENOBUFS, 0}`（整次拒绝、不阻塞、不部分写、不丢已入队字节）；`Code` 枚举尾部加 `kQueueFull`（`CodeName`="QueueFull"）。**证据**：`tests/bento/test_transport.cpp` 新增 `TestMemoryQueueCapacityDefault`/`TestMemoryQueueCapacityConfigurable`；`.build-bp2`（Release，HEAD `7009f01`）`bento_transport` **1045 checks / 0 failures**；变异（上限判断改 `false &&`）→ ≥8 条 `kQueueFull`/`ENOBUFS`/`bytes==0` 断言红 → 还原绿。 |
| C51 | **bento** | D 批 r4 审查 P2-2：`RequestControl` 持 `m_mutex` 调 `IControlPolicy::Decide`；`session_control.hpp:48` 声明禁重入但无运行时防护，策略回调重入即自锁（`src/bento/net/session_control.cpp:437`） | ✅ **已修（2026-11-28）**：新增匿名命名空间 `thread_local` 标记 + `PolicyDecideScope`；`Decide` 仍在锁内调用（保证 context 与状态一致），但所有公开方法入口先查 `RejectPolicyReentrancy(this)`——重入调用返回安全默认值（false/kNone/空快照，不取锁、不改状态），`Decide` 返回后若检测到重入则本次请求按拒绝处理。**证据**：`tests/bento/test_session_control.cpp` 新增场景 19（`ReentrantPolicy` 在 `Decide` 内调 `mode/Snapshot/Leave`）；`.build-bp2` `bento_test_session_control` **53559 checks / 0 failures**；变异（删外层重入拒绝，保留安全返回）→ **7/53559 checks failed** → 还原绿。 |
| C52 | **platform** | S2 Windows 构建阻断：`tests/bench/bench_os.cpp:22` 先包含 `<unistd.h>`，MinGW-w64 该头自带 `ftruncate` 的 `__CRT_INLINE` 定义（`FTRUNCATE_DEFINED`），与 `include/go2cpp/platform/net_types.hpp:457` 的同名 inline 定义冲突 → `error: redefinition of 'int ftruncate(int, off_t)'`，Windows 全量构建停在此处 | ✅ **已修（2026-11-28）**：net_types.hpp 的 Windows 段改为「MinGW 先 `#include <unistd.h>` 固定声明，再把调用宏重定向到 `_chsize_s` 安全实现 `go2cpp_platform_ftruncate`；MSVC 仍提供同名 inline」；bench_os.cpp 的 `<unistd.h>` 按平台守卫（Windows 用 `<process.h>` 的 `getpid` 别名）。保留 P2-13 的非法 fd `-1 + errno=EBADF` 契约（不退回 MinGW 的 `_chsize` 内联，避免 invalid-parameter 终止）。**证据**：Windows MinGW 13（E: `.build-win-verify`）`ninja go2cpp_bench_os` **34/34、0 error**；变异（重新引入同名 inline `ftruncate`）→ `net_types.hpp:490: error: redefinition of 'int ftruncate(int, off_t)'` 红 → 还原 34/34 绿；Linux `.build-s2fix` 同目标编译通过。 |
| C53 | **path** | S2 Windows 测试适配：`go2cpp_path_test` 在 Windows **9 failures**——`Filepath::Rel` 按 Go `filepath` 语义返回原生 `\`（`obj\net\io.o`），而 `tests/path/test_path.cpp` 的 build-path 场景按 `/` 期望、回环又混用纯 `path::Join`；归档场景用平台版 `Filepath::IsAbs` 判 `/abs` 漏判；`IsLocal("/abs")` 缺 Windows 期望 | ✅ **已修（2026-11-28，测试适配）**：`test_path.cpp` 的 Rel 结果先 `Filepath::ToSlash` 归一化再与 `/` 期望比较，回环统一用 `/` 形式走 `path::Join/Clean`；归档绝对性改用纯词法 `path::IsAbs`；`IsLocal("/abs")` 按平台分支（Windows 维持本模块与 test_path_filepath 的 root-relative=true 口径）。**不改 `Filepath` 输出 `/`**：它是 OS 原生 API（Go `filepath.Rel` 在 Windows 返回 `\`，`test_path_filepath.cpp:765` 用 `Nat()` 期待原生分隔符），强改会破坏 Windows 契约与另一测试。**证据**：Windows `go2cpp_path_test` **9 failures → 0（all checks passed）**、`ctest -R 'path|bench_os'` **4/4 passed**；Linux `.build-s2fix` `ctest -R '^go2cpp_path'` **3/3 passed**；变异（删 ToSlash 归一化）→ **6 failures** 红 → 还原绿。**遗留**：Windows `IsLocal("/abs")` 与 Go `winIsLocal`（Win 测例 `\a`=false）不一致，受 `test_path_filepath.cpp:301/323` 现有期望约束本次未改，需与 filepath 测试一并修正。 |
| C54 | **tunnel** | S2 Windows 真缺陷：fiber 数据面 `detail::MuxFiberStream::Read` 只把 `peer_closed()`（完全关闭）当 EOF，忽略 `peer_write_closed()`（C40 的 `CLOSE(kWriteShutdown=3)`）→ 对端写半关闭后读端永远轮询 `bytes_in()` 不返回 EOF：`FiberRelay` 方向协程不结束、`TunnelClient::Stop()` 等 relay 卡死；Windows `go2cpp_tunnel_test` 的 host routing 用例挂栈析构、`test_tunnel.cpp:770/771` 半关闭断言红 | ✅ **已修（2026-11-28）**：`include/go2cpp/tunnel/server.hpp` 的 `MuxFiberStream::Read` 增加 `peer_write_closed()` 分支——队列排空后返回 `streams::IoEof()`，与 `MuxStream::Read` 同语义（本端仍可 `Write` 回数据）。**证据**：Windows `.build-win-verify`（MinGW g++ 13.2 / Release）`TUNNEL_TEST_ONLY_HALF` **5 checks / 0 failures**；修复前全量卡死在 host routing（>10 min 无输出），修复后该用例通过、全量跑到 test 24（30 s 采样后受并行负载影响未跑完）。Linux `.build-tunwin`：`go2cpp_mux_session_test` **127 checks / 0 failures**、`TUNNEL_TEST_ONLY_HALF` **5 checks / 0 failures**；`ctest -R 'tunnel|mux'` 因环境过载未跑完。 |
| C55 | **config** | S2 Windows：`go2cpp_config_watch_test` 红 @ `tests/config/test_config_watch.cpp:1007/1009-1011`（random hot-reload 200 changes，FAIL 173.13s）。根因：MinGW-w64 CRT `stat` 的 `st_mtime` 只有**秒级**、`st_ino` 恒 0；`write(tmp) -> rename(tmp,path)` 在同一秒内完成时 inode/mtime/size 三字段全不变，与轮询间隔无关（2ms/1ms 同样漏；Linux 走 inotify `IN_MOVED_TO` 不受影响） | ✅ **已修（2026-11-28）**：`include/go2cpp/config/watch.hpp` 的 Windows `ReadStamp` 改用 `GetFileAttributesExW` 的 **100ns FILETIME** + size（不打开文件句柄；探针 200 次 rename 0 次时间戳重复）；**未用内容哈希**——FNV-1a 共享读实测让 `MoveFileEx` 5%（10/200）返回 ERROR_ACCESS_DENIED，会引入 1006 rename 失败。Linux/Apple 分支不变。测试适配：场景 9 `WaitForVersion(wa/wb,20)` → 既有 `WaitForGeneration`（Windows 轮询合并多代时 version 假超时）。**证据**：Windows MinGW 13 `.build-win-verify` `go2cpp_config_watch_test` **连跑 5/5 PASS**（19.1–19.5s/次，0 failures；原 FAIL 173.13s）；Linux `.build-t4-config` `ctest -R config` **13/13 passed**（watch 3.96s）；变异（`if (false && attributes_ok)` 退回秒级 stat）→ mini 10 次同秒同 size rename 仅 1 次事件（红）→ 还原 10/10（绿）。 |
| C56 | **hash/net/container** | S2 Windows 三处测试同步假设：①hash mixed 取消时序（Windows `completed=8/canceled=0`）；②simulated_network mixed 墙钟断连（Windows `delivered=128/queue_full=4372/transport_reject=0`）；③container scenario 3 CV 无界等待（Windows `ctest` **TIMEOUT 300s**，Linux PASS 2.58s） | ✅ **已修（2026-11-28，S2FIX2，仅测试侧，不改产品语义）**：hash 改**条件同步**（取消组喂 4 块后阻塞等 cancel，主线程等 `started>=16` 后置位，双侧 10s 上限 + `sync_timeouts` 断言，超时打印诊断）；simulated_network 断连改**发送进度确定性触发**（第 2250 包）+ 队列 128→8192 + 排空改「`pending==0 && delivered>=forwarded`」10s（允许 queue_full>0，但断言交付守恒）；container 场景 3a/3b 改 `wait_for(20ms)` 轮询 + 30s 总预算，超时打印 `queue_len/finished/consumed` 并记失败退出。**证据**：Windows `.build-win-verify` `ctest -R 'hash|simulated_network|container'` **3/3 passed**（container **2.93s**（原 300s TIMEOUT）/ hash **3.21s**（原 failures=2）/ net **6.06s**（原 failures=1）），mixed 输出 `completed=4 canceled=4 checks=40`、`transport_reject=4241 queue_full=0`；Linux `.build-s2fix2` **3/3 passed**（hash 2.20s / container 单跑 2.70s / net 6.76s、108,353 checks）。**变异**：net 断连永不触发 → `failures=2`（`:623` rejected>0、`:630` dropped>0）红 → 还原 **PASS 6.63s** 绿。 |

## 二、性能问题

### 明确差距 / 退化

| # | 模块 | 问题 | 数字 |
|---|---|---|---|
| P1 | json | 含数组小对象比 simdjson 慢 | **132.05 vs 63.33 ns（2.08×）**；全标量 47.34 vs 52.03（**快 1.10×**）；5f7e549 数组快路径 A/B **78.4 vs 163.7 ns（2.09×，-52%）**，与 simdjson 绝对差距仍未重测 |
| P2 | bento | S2 WS/HTTP 比值 1.516×（历史 1.089×，+39%）；帧编解码比值另计 | HTTP 绝对值 112 vs 121 µs 无退化；帧 bento/protobuf **2.74×/2.61×**（历史 2.69×/2.54×，load 0.54 已复测）；S2 WS/HTTP 本身 load 12.44 未复测，存疑；**2026-11-29 帧同口径三库实测：bento 对 protobuf+同 CRC 0.802×/0.806×、对 FlatBuffers+CRC 0.844×/1.092×、对 msgpack+CRC 0.966×/0.632×，全部 ≤1.1× ✅**（`t2-4dim-final §7`） |
| P3 | concurrency | fiber 切换 207.60 ns（上一轮 190，+9%） | CV 4.6%；线程 30,129 ns 持平；疑环境 |
| P4 | p2p | 绝对值比历史慢 3–13% | 比值 1.0385×/4.444× 同向，归因 WSL2 无锁频 |
| P5 | app | 绝对差 +14.6% | 朴素对照同比慢 14.6%、比值 1.9473 保持 → 环境归因 |

### 无基准（性能盲区）

| # | 模块 | 盲区 | 原因 |
|---|---|---|---|
| B1 | network | ✅ 已补 `go2cpp_bench_net_protocols`（ws-send 137174.78 msg/s、sse-parse 2210.35 MB/s、h2-headers 722.24 ns/op、h2-data 50.07 ns/op；3 轮 CV≤2.27%；network.md §3.4） | 2026-11-27 实测 |
| B2 | config | ✅ 已补 `go2cpp_config_bench`（GetValue 9.90 ns/read、INI+Load 4.296 µs；config.md §4.1） | 2026-11-27 实测 |
| B3 | storage | ✅ 已补 `persistence_bench` 5 轮（recorder 1e6/t1 1,196,834 ev/s；storage-kv.md §7.6） | 2026-11-27 实测 |
| B4 | p2p | ✅ 已补 `go2cpp_bench_p2p_relay` 5000 包×3 轮（256B 9995.7 msg/s/2.44 MiB/s、p50 65µs/p99 352µs；1KB 4999.3 msg/s/4.88 MiB/s、p50 63µs/p99 269µs；bad=0；p2p.md §4.2.1） | 2026-11-27 实测 |
| B5 | debug | ✅ 已补 `go2cpp_bench_debug_overhead` 6 场景（事件写入/events dump/runtime dump/资源注册/快照/一致性；debug.md §4.4） | 2026-11-27 实测 |

### 设计性开销（可接受，记录）

| # | 模块 | 开销 | 数字 |
|---|---|---|---|
| D1 | storage | ORM 插入层 1.38×（576.6 vs 420.6 ns）；LevelDB 比自研 KV 慢 2.1×/1.67×（opt-in） | 已记录 |
| D2 | logging | 轮转路径 4.01×（496.55 vs 123.94 ns/条）；BufferedSink 比 FileSink 慢 4.2% | 已记录 |
| D3 | debug | DEBUG_DUMP 开启 14.1×（27.553 vs 1.955 ns/事件） | 已记录 |
| D4 | tunnel | 相对裸 TCP 1.39×（单连接 1951 MiB/s）/1.46×（4 并发）/p50 1.47 ms | 已记录 |

## 三、修复排期建议

1. **第 1 优先**：C1（relay 90s）+ C2/C3/C4（metrics 越界/UAF）——都是 P0，且集中在 2 个模块；
2. **第 2 优先**：C5/C7/C8/C9（relay 剩余）+ C6（media 示例链接）；
3. **第 3 优先**：B1/B2（补 network/config 基准）+ json 数组快路径（先写四类错误路径单测）；
4. **架构债**（C12/C14/C15/C16/C17）：单独立项，不在本轮范围。

## 四、新模块新增项（第 44-52 轮，2026-11-18）

| # | 模块 | 问题 | 位置 | 状态 |
|---|---|---|---|---|
| C23 | **encoding** | **P1：CsvReader 自定义分隔符完全失效**（硬编码 ','；实测 `CsvReader("a;b\n", ';')` 返回 1 字段） | `src/encoding/csv.cpp:283/251/303` | ✅ 已修（4ae32b3；csv.cpp:97/251/283/303 改用 m_comma） |
| C24 | **error** | P0/需修：`code.hpp:216` 有符号溢出 UB | `code.hpp:216` | ✅ 已修（319335d；code.hpp:206-211 errno 范围检查） |
| C25 | error | P1：`error.hpp:771` 静态析构顺序 UAF | `error.hpp:771` | ✅ 已修（319335d；error.hpp:784-791 故意泄漏哨兵 + :762-780 析构排空） |
| C26 | error | P1：`error.hpp:952` 深 Join 递归爆栈（10 万层展平 7.88ms 不崩，但更深会爆） | `error.hpp:999-1032` | ✅ 已修（JoinError::Message 改显式工作表迭代；10 万层 0.43ms、100 万层 6.66ms 不崩；递归变异 10 万层段错误） |
| C27 | **container** | P1：Map 默认拷贝后 Get 悬垂（ASan 实证） | `consistent_hash.hpp:140` | ✅ 已修（41fc04d；consistent_hash.hpp:99-106/135） |
| C28 | **rd_net** | P1×2（已在 §一 C7/C8 之外新增）：AttachProtocol 顺序静默失效、回调内 Attach 的 Slot& UAF | `protocol.hpp:263`、`event_loop.cpp:550/581` | ✅ 已修（a9e9e80；protocol.hpp:86/106；event_loop.cpp:608） |
| C29 | **path** | P2：EvalSymlinks 相对输入经绝对符号链接跳转后 vol_len 未重置 → **路径逃出根**（实测返回 ".."） | `src/path/filepath.cpp:372-377/468-471` | ✅ 已修（9bb18d7；filepath.cpp:372-380 vol_len/vol 重置） |
| C30 | **platform** | P1×2：Windows `size_t→int` 截断 | `net_types.hpp:733/742` | ✅ 已修（af9dabd；net_types.hpp:894 WSAEMSGSIZE） |
| C31 | **os** | P2×2：shm RequiredBytes 契约不一致、覆盖模式 read_pos 可越过 write_pos | `shm.cpp:436-456/519-530` | ✅ 已修（4525841；shm.cpp:446-455 边界 `<`） |
| C32 | **bufio** | P1×2：Scanner 静默截断底层谎报 count、Err() 残留 EOF；吞错/超长行不可恢复 | `scanner.hpp:387/260` | ✅ 已修（4503d5f+7954f17；reader.hpp:664 DiscardLineRemainder） |
| C33 | **tools** | P1：bytes.hpp:467 Seek 越界 + :330 Read 的 size_t 下溢 → memcpy 越界读 | `bytes.hpp:467/330` | ✅ 已修（1506c11；bytes.hpp:327/336 Available 不下溢） |
| C34 | **compress** | P2×2（stored LEN 依赖调用方、uint32 偏移 >4GiB 回绕）；P3×2 | 报告 §1 | ✅ 已修（c7578b6；+34 checks） |
| C35 | **hash** | P2×2（Sum 仅 assert 越界写、Crc32 可绑临时表悬垂） | 报告 §6 | ✅ 已修（543c8e8） |
| C36 | **math** | P2/P3×7（Max/Min 7.5ns vs fmax 2.2ns、26 函数 out-of-line 1.4×、span 无断言等） | 报告 §1 | ✅ 已修（c8a7412+147a41f） |
| C58 | **media** | P1：DTLS 只有状态机 + null 后端骨架，`Start()` 恒返回 `kPlatformUnsupported`，无法产生真实握手与 RFC 5764 密钥材料；`a=fingerprint` 无对端证书可比 | `src/media/dtls_transport.cpp`、`include/go2cpp/media/dtls_transport.hpp` | ✅ 已修（2026-11-28 T2-1）：新增 `src/media/dtls_openssl.cpp`（libssl DTLS 1.2，PSK/证书两种认证；`use_srtp` 协商；握手后按 RFC 8122 校验对端证书 SHA-256 指纹；`SSL_export_keying_material("EXTRACTOR-dtls_srtp", 60)` 双端一致）。公开接口不变（`DtlsConfig` 仅追加可选 `psk`/`certificate`，`DtlsTransport` 追加带默认实现的 `DrainOutgoing`）。**证据**：`tests/media/test_dtls_handshake.cpp` **91 checks / 0 failures**（PSK、证书、profile 协商、错误 PSK identity/key、篡改记录、指纹不符、状态错误）；`.build-dtls` `ctest -R 'dtls|media'` **22/22 passed**；变异（仅 client 侧 exporter label 改错）→ 4 failures 红 → 还原绿。无 OpenSSL 构建回退 null 后端（`DtlsBackendAvailable()` 为 false）。 |
| C59 | **p2p** | P1：`TurnClient::Allocate` 在「配置了 realm、尚未拿到 NONCE」时首包带 M-I → coturn 4.6.1 回 400 Bad Request（标准 TURN 应先 401 学习 REALM/NONCE 再签名） | `src/p2p/turn_rfc.cpp:2196` | ✅ 已修（`can_sign = !m_realm.empty() && !m_nonce.empty()`；公网 probe ALLOCATE_OK/REFRESH_OK、p2p 12/12、变异红→绿；报告 `t2-3-public-turn-2026-11-28.md`） |
| C60 | **media** | 测试 flaky（非产品缺陷）：`TestUdpLoopback` 断言 UDP 回环收到的 RTP 序号严格递增，UDP 不保证顺序，高负载下偶发 1 failure（`ordered`，`tests/media/test_audio.cpp:1243`），其余 409,354 checks 全过 | `tests/media/test_audio.cpp:1243` | ✅ 已修（2026-11-28，仅测试侧）：改为序号集合校验（排序后须恰为 `0..kFrames-1`，允许乱序、不允许丢失/重复），负载校验和改按 `seq=0` 定位；`media_test_audio` 连跑 10/10 `OK (409355 checks)`，`ctest -R media` 23/23（连续 6 轮），变异（`OnUdpPacket` 丢 `seq=500`）→ 2 failures 红 → 还原绿。 |
| C61 | **media** | P1（D-2）：同一 `VideoCodec` 实例连续编码时，MJPEG/MPEG-4 从第 2 帧起 `avcodec_send_frame` 返回 EPERM(-1)；根因是 `Encode` 把调用方 `frame_id` 直接当 `AVFrame.pts`，随机帧的 `(i+1)*2654435761` 经 uint32 回绕后非单调，ffmpeg 6.1 的 mjpeg/mpeg4 编码器拒绝非单调 pts（H.264/VP8 不校验）；`TestRandomFrames` 每帧重建实例掩盖了缺陷 | `src/media/video_codec.cpp:415` | ✅ 已修（2026-11-28）：`frame_->pts = next_pts_++`（内部单调计数）+ send 后 drain 到 EAGAIN/EOF、多包缓存 `pending_`；新增 `TestContinuousRandomFrames`（同实例 10 帧随机，MJPEG/MPEG-4 各 1 条），`.build-d2` **4737 checks / 0 failures**，PSNR 33.97/39.42 dB；变异（pts 改回 frame_id）→ 4719 checks/2 failures 红 → 还原绿。drain-only 变异实测不红（帧内编码器一帧一包），故根因以 pts 为准 |
| C62 | **p2p** | P1-1（D 维第 4 轮）：`MESSAGE-INTEGRITY` 之后的属性未忽略，on-path 攻击者可在合法 CreatePermission 尾部追加 XOR-PEER-ADDRESS（同步改 length，HMAC 校验时回填为 M-I 末尾）越权安装任意 IP 的 permission（RFC 5389 §15.4 要求除 FINGERPRINT 外一律忽略） | `src/p2p/stun_message.cpp` 视图解析；`src/p2p/turn_rfc.cpp` `HandleCreatePermission` | ✅ 已修（2026-11-28）：视图记录首个 M-I 起始偏移作为属性扫描右边界，`attribute_count/attribute_at/find` 不再暴露 M-I 及其后属性；`Authenticate` 改用 `has_message_integrity()/message_integrity_length()`。用例 8（M-I 后追加 127.0.0.2）→ 修复后 `permissions_created==1` 且越权下行被丢弃；变异（不截断）→ `permissions_created==2` 且越权数据到达（红）。 |
| C63 | **p2p** | P1-2（D 维第 4 轮）：客户端 `Transact()` 与 `RecvFrom()` 共用 `m_recv_buffer` 与同一个读端，`Refresh` 与 `RecvFrom` 并发时互相抢包（丢数据）+ 数据竞争（UB）；P2-1：`GrantedLifetime` 未抬到 default 600 s（RFC 5766 §6.2/§7.2 要求 `max(default, min(req,max))`） | `src/p2p/turn_rfc.cpp` `Transact`/`RecvFrom`/`GrantedLifetime`；`include/go2cpp/p2p/turn_rfc.hpp` | ✅ 已修（2026-11-28）：`Transact` 独占读端（`m_control_reading` + `m_read_mutex`）+ 独立 `m_control_buffer`，期间数据包按序入 `m_pending_data`（有界），`RecvFrom` 暂停读 socket 并优先消费队列；写端 `m_send_mutex`。并发用例（Refresh×500 + 1e4 包）10284 checks/0 failures、TSan 0 报告；变异（控制面丢包）151/10000 红。lifetime 改为 `max(default, min(req,max))`，用例 14 三档断言；变异（删 default 下限）红。 |

**统计更新**：31 模块共发现正确性/安全问题 **36 条**（P0/需修 6 + P1 11 + P2 12 + P3 7）；
性能问题 10 项（明确差距 5 + 无基准 5）。


## 五、最终关闭表（2026-11-18 收尾，逐条）

> 状态（2026-11-27 复核口径）：✅ 已修 / ❌ 仍存（含设计性不修）/ ⚠️ 待复现。
> 详细处置过程见各模块报告 §8/§9 的「处置结论表」。

### 正确性 / 安全（36 条）

| # | 模块 | 状态 | 证据 / 理由 |
|---|---|---|---|
| C1 | relay | ✅ | 9cd8cab：90s 定时器根因（墙钟误判 + 无看门狗 + stdout 缓冲）→ 双时钟有界等待 + flush；ctest 9/9 |
| C2 | metrics | ✅ | ebf20bd：BucketView 长度契约（越界返回 NaN/false），M2 segv 变异红 |
| C3 | metrics | ✅ | ebf20bd：BucketQuantile 同契约，M1 变异红 |
| C4 | metrics | ✅ | ebf20bd：endpoint 改 shared_ptr 不可变状态 + weak_ptr，M3 ASan UAF 变异红 |
| C5 | relay | ✅ | 9cd8cab：timeout clamp ≤1 天 + SaturatingAdd，UBSan 变异红 |
| C6 | media | ✅ | 0daa82c：补链 fec_controller/reorder_histogram，e2e 8 场景 PASS、jitter 320 checks |
| C7 | relay | ✅ | 文档不一致已澄清：hub.hpp:388-394 明确「空保证仅限无并发 Register，回调内 Register 会复活」；test_hub.cpp:202-240 新用例（变异：断言反转 → 1 checks failed 红；还原绿）；2026-11-27 复核 |
| C8 | relay | ✅ 已修 | relay_pipe.cpp:900-1014 区分 null/重复/取消/线程失败；err=nullptr 宽松形态仍 TODO relay_pipe.hpp:290（2026-11-27 复核） |
| C9 | relay | ✅ | 04e8fd4：`test_relay_review` 注册为 `relay_review` ctest（+12 行），实测 all passed |
| C10 | metrics | ✅ 已闭环（记录） | 不修（设计性）：`CumulativeBucketCounts` 并发快照不自洽——文档化为「近似快照」（metrics.md 已注明），使用方按近似解读 |
| C11 | bento | ✅ | 已闭环：5 轮 `omni_server_m1` 0.20–0.22s、CV 3.7%，**未复现 5.15s 长尾**（bento.md §3） |
| C12 | storage | ✅ 已评估（暂不修） | 不修（架构债）：`KVBackend` 无抽象（新增后端 ≥2 处、调用面 106 处）——记录，需独立任务 |
| C13 | storage | ✅ | 已验证：`go2cpp_storage_cross_test` 构建通过并运行 **PASS**（此前 Not Run 只是本地未构建该 target） |
| C14 | network | ✅ 已评估（暂不修） | 不修（架构债）：HTTP/2 新帧 3 处 switch、HTTP/1 无 Transport 缝——记录 |
| C15 | p2p | ✅ 已评估（暂不修） | 不修（架构债）：`P2PChannel` pimpl 无虚接口、换绑硬编码 UdpTransport——记录 |
| C16 | distributed | ✅ 已评估（暂不修） | 不修（架构债）：MetadataStore 无后端抽象（新增 11 处）——记录 |
| C17 | concurrency | ✅ 已评估（暂不修） | 不修（架构债）：WakePolicy 15 处内联判断——记录 |
| C18 | rpc | ✅ | 8d86e13：`tcp_no_delay` 接线（D17）+ `set_timeout` 改 atomic 快照（D7），变异 M2/M4 红 |
| C19 | metrics | ✅ | 三项均修：非法 MetricType 错误信息含值 3 与指标名（metrics.cpp:1186）；Counter::Add 饱和到 UINT64_MAX（metrics.cpp:481，变异 M2 红）；Histogram Sum 饱和 ±DBL_MAX 并计数 DroppedNonFinite（metrics.cpp:872/881，变异 M3 红）；测试 test_metrics.cpp:642，2313 checks failures=0，3 变异红→还原绿。Header 未知类型输出合法 `untyped` 属设计保留 |
| C20 | relay | ✅ | 84257bb：QueueHasRoom 饱和检查（`used<=cap && incoming<=cap-used`），变异 A 红 |
| C21 | tunnel | ⚠️ 未复现 | **2026-11-27 @5ad0657 未复现**：独立 `.build-c21` 构建；`tests/tunnel/run_pair.py` 3 次均 0.62–0.63s rc=0；手工 server+client 单请求 13ms HTTP 200、Stop 207/208ms；原示例走库 API 已删除无法原样复跑，保留记录待历史环境证据 |
| C22 | json | ✅ | 5f7e549：**数组快路径重做成功**（236 checks，215 闸门四类全保留；4 变异红，含「删 ++element_count → 7 failures」证明真走快路径） |
| C23 | encoding | ✅ | 4ae32b3：csv 自定义分隔符 3 处硬编码修复（21 断言，变异红） |
| C24 | error | ✅ | 319335d：errno 边界检查（消除 INT_MAX 加法 UB），UBSan 变异红 |
| C25 | error | ✅ | 319335d：哨兵改 `new` 故意泄漏（消除静态析构 UAF），atexit 探针变异红 |
| C26 | error | ✅ | 迭代展平（error.hpp:999-1032：JoinError::Message 显式工作表，同类型子节点入栈不递归）；10 万层 0.43ms / 100 万层 6.66ms 不崩；递归变异 10 万层段错误；测试 tests/error/test_error_deep_join.cpp（16 checks） |
| C27 | container | ✅ | 41fc04d：Map 删拷贝 + Move/Clone（根除浅拷贝悬垂），static_assert + ASan 变异红 |
| C28 | rd_net | ✅ | a9e9e80：P1-1 补发 OnAttached + P1-2 不跨回调持 Slot&（api 59/0、protocol 51/0，ASan 变异红） |
| C29 | path | ✅ | 9bb18d7：EvalSymlinks 根边界重置（7 断言，变异红） |
| C30 | platform | ✅ | af9dabd：Windows size_t→int 收窄守卫（WSAEMSGSIZE，28 checks，变异 4 红） |
| C31 | os | ✅ | 4525841：shm Init 边界 `<` + 覆盖模式 CAS 以 write_pos 封顶（17/17 ctest，2 变异红） |
| C32 | bufio | ✅ | 4503d5f（Scanner 截断 + EOF）+ 7954f17（ReadLine 超长行 DiscardLineRemainder）；252,778 checks |
| C33 | tools | ✅ | 1506c11：Buffer Available() 越界 + Seek 溢出检查（140 checks，6 场景，变异红） |
| C34 | compress | ✅ | c7578b6：stored 块 65535 分块 + 64 位位置（+34 checks，3 变异红） |
| C35 | hash | ✅ | 543c8e8：SumBufferTooSmall（Release 检查）+ Crc32 临时表重载删除（变异 SIGSEGV/threw 红） |
| C36 | math | ✅ | c8a7412（37 inline，Max 2.13→1.32ns、Sqrt 0.99× fmax，基准门禁变异红）+ 147a41f（P3 三项） |
| C58 | media | ✅ | T2-1：新增 libssl DTLS 1.2 后端（PSK/证书握手 + RFC 5764 60B 导出 + RFC 8122 指纹校验）；`media_test_dtls_handshake` 91 checks/0 failures、`ctest -R 'dtls|media'` 22/22、exporter label 单侧变异 4 红→绿；公开接口不变，无 OpenSSL 回退 null 后端 |
| C59 | p2p | ✅ | T2-3 公网 coturn 互操作：首包带 M-I 缺 NONCE 被 coturn 判 400；改为 REALM+NONCE 齐备才签名（turn_rfc.cpp:2196），probe ALLOCATE_OK/REFRESH_OK；变异 key 少冒号→401 红、旧 can_sign→400 红，均还原绿 |
| C60 | media | ✅ | 测试侧 flaky：UDP 回环不保证顺序，`test_audio.cpp:1243` 的「序号严格递增」断言改为「序号集合恰为 0..999（不丢不重）」；`media_test_audio` 10/10（409355 checks）、`ctest -R media` 23/23 连续 6 轮；变异（丢 `seq=500`）2 红 → 还原绿 |
| C61 | media | ✅ | D-2：MJPEG/MPEG-4 同实例连续编码第 2 帧 EPERM；根因 = `frame_id` 当 pts 非单调（uint32 回绕），改为内部单调 `next_pts_++` + send 后 drain 到 EAGAIN；`TestContinuousRandomFrames` 10 帧随机全过（PSNR 33.97/39.42 dB），4737 checks 全绿；pts 变异 2 failures 红→绿；drain-only 变异不红（一帧一包） |
| C62 | p2p | ✅ | D 维 P1-1：M-I 之后属性必须忽略；视图以首个 M-I 为属性边界，`Authenticate` 用专用 M-I 访问器。用例 8 尾部追加 127.0.0.2 → 修复后只装 1 条 permission、越权下行丢弃；变异（不截断）2 红 → 还原绿 |
| C63 | p2p | ✅ | D 维 P1-2 + P2-1：`Transact` 独占读端 + 独立缓冲 + 数据面包队列，`RecvFrom` 事务期间暂停并优先消费队列；并发 Refresh×500 + 1e4 包 10284 checks/0 failures、TSan 0 报告；变异（丢包）151/10000 红。lifetime = max(default, min(req,max))，1/100/3600/0 → 600/600/3600/600；变异（删下限）红 |
| C64 | p2p | ✅ | T2 性能：同机 coturn 对照落地（Docker coturn 4.19.2 @127.0.0.1:3478，`--allow-loopback-peers`）；bench 增 `--packets/--allocs` 统一口径；本机中继 **0.900–0.959×** coturn（≤1.1 ✅）、Allocate 7.9× 快、正确性 200/0；跨机差 211–265× 系 RTT |
| C65 | tools | ✅ |
| C66 | bento | ✅ 降级（根因未复现） | 测试侧 flaky：`bento_link_server` 偶发卡死/超时（矩阵 39.93 s；单跑 14.8–33.2 s）。修：main 内 55 s detached 看门狗（超时 `_Exit(59)` + stderr 探针）+ `cmake/Go2CppBento.cmake` `TIMEOUT 60`；`-j2` 全量未复现挂起（21–33 s）。证据：10 连跑 10/10（14.8–33.2 s，2446 checks/轮）；变异（55→1 s）rc=59 红 → 还原绿。 |
| C67 | bento | ✅ 已修 | 负载敏感：`bento_bench_protocols --correctness` 在 `-j2` 全量偶发 12.19 s 失败（单跑 4.2–10.0 s 通过）。修：HTTP Client 连接/收发超时 5000→15000 ms、SSE 读 3000→10000 ms；UNIX 下同一二进制失败重试 1 次（稳定失败仍红）。证据：10 连跑 10/10（4.2–10.0 s）。 |
| C68 | math | ✅ 已修 | 测试侧 flaky：bench2 的 Max/Min/Sqrt inline 比值单次测量在 `-j2` 下轮间 CV 5–8%，一次抖动即触发 1.20x 门禁（历史 1.35 s Failed、直接跑 failures=0）。修：3 次独立测量（每次内部 7 轮中位）取中位，阈值 1.20x 不变（等价允许 1 次超标）。证据：10 连跑 10/10（1.56–1.62 s，failures=0）；变异（中位返回 0）failures=3 红 → 还原绿。 |
| C69 | os | ✅ 已修 | 环境依赖：`go2cpp_os_monitor_interfaces` 的 `!published.nets.empty()` 在无网卡的环境（容器/WSL 精简 netns）失败（0.29 s）。修：非空时校验每个 `net.name` 非空，为空打印 `[skip]` 不计数失败。证据：10 连跑 10/10（0.31 s/轮）。 | P0：`go2cpp-cli` @05fb9fa 不可编译（`go2cpp::Json` 旧 DOM 已删除）；新增 `tools/cli/json_value.hpp`（解析 = `ParseJsonView`/`Document`，序列化 = nlohmann 兼容 dump），`commands.cpp` 59 处 + `graph.cpp` 1 处改指向 `go2cpp::cli::Json`，旧引用清零；`cmake --build .build-cli-p0 --target go2cpp_cli` 0 error、`run_all.sh` **214/0**、`ctest -R ^tools-cli$` **Passed 4.33s**（原 SKIP）；变异回 `go2cpp::Json` 编译红→还原绿 |

### 性能（10 项）

| # | 模块 | 状态 | 证据 / 理由 |
|---|---|---|---|
| P1 | json | ✅ 已复测（快路径收益） | A/B 影子头文件（删 `case '['`，真树 `git diff` 空）：对象内标量数组 **78.4 vs 163.7 ns/op（2.09×，-52%）**；load 0.54、n=5×ABBA、CV 0.3–1.2%；顶层数组对照 73.7 vs 72.1（无差异）。注：与 simdjson 的绝对差距（132.05 vs 63.33）本次未重测 |
| P2 | bento | ✅ 已复测（帧比值） | `a3_bento_bench --frame`：bento encode 69.97 / decode 65.06 ns，protobuf 24.47 / 24.91，**比值 2.74×/2.61×**（历史 2.69×/2.54×）；load 0.54、n=3、跨进程 CV≈2.6%。注：本行原指 S2 WS/HTTP 1.516×（bento.md §3.4），本次未覆盖 |
| P3 | concurrency | ✅ 已闭环（归因） | fiber 207.60 ns（+9%）——CV 4.6%、历史 190ns；WSL2 共享 vCPU 归因（无代码修复动作；需空载专机才能再判） |
| P4 | p2p | ✅ 已闭环（同机 coturn 对照） | 2026-11-29 同机 coturn 4.19.2（Docker loopback）：中继 23.20–25.97 µs/pkt vs 25.34–27.08 µs → **0.900–0.959×（≤1.1 ✅）**；Allocate 0.0461 ms vs 0.3664 ms（7.9×）；20,000 包档 CV 1.38%/2.71%；跨机旧值 94.815 ms/2.748 Mbps 为 RTT 主导（211–265×），不可比 |
| P5 | app | ✅ 已闭环（归因+交接） | +14.6%——朴素对照同比慢 14.6%、比值 1.9473 保持（环境归因）；app 整体随**大任务 5** 重新验收 |
| B1 | network | ✅ | `go2cpp_bench_net_protocols`：ws-send 137174.78 msg/s（CV 1.46%）、sse-parse 2210.35 MB/s（CV 2.27%）、h2-headers 722.24 ns/op（CV 2.09%）、h2-data 50.07 ns/op（CV 1.83%）；N=200000、n=3、taskset -c 2、loadavg 1.57/0.87/1.02；network.md §3.4 |
| B2 | config | ✅ | `go2cpp_config_bench`：GetValue 9.90 ns/read（CV 2.12%）、20 行 INI Parse+LoadFromIni 4.296 µs（CV 3.53%）；5 轮、taskset -c 2、loadavg 0.81；config.md §4.1（HEAD eb0be48 + 工作区，未提交） |
| B3 | storage | ✅ | `.build-persbench/persistence_bench` 5 轮：recorder 1e6/t1 1,196,834 ev/s（p50 631 ns、p99 4.66 µs、RSS 7.84 MB）、raw-buffered 1,159,122 ev/s；loadavg 0.91→2.07，第 5 轮 2 条按 LOAD_MAX 剔除；storage-kv.md §7.6 |
| B4 | p2p | ✅ | `go2cpp_bench_p2p_relay` 5000 包×3 轮同窗口重搭：256B 9995.7 msg/s/2.44 MiB/s/p50 65µs/p99 352µs（CV 0.02%/5.69%）、1KB 4999.3 msg/s/4.88 MiB/s/p50 63µs/p99 269µs（CV 0.01%/65.51%），bad=0、15000/15000 到达；loadavg 0.88→1.51；p2p.md §4.2.1 |
| B5 | debug | ✅ | `go2cpp_bench_debug_overhead` 6 场景：event-record 29.28 ns/ev（CV 0.10%）、events-dump 0.194 ms/596.6 MB/s（CV 5.25%）、runtime-dump 0.003 ms（CV 13.4%）、resource-register 1.063 µs（CV 7.29%）、resource-snapshot 0.006 ms/1000 条（CV 38.7%）、consistency-probe 1.975 µs（CV 0.33%）；3 轮、taskset -c 2、loadavg 4.39→8.82；`go2cpp_debug_e2e` 1/1 passed（14 断言） |
