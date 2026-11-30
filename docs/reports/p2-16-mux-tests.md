# P2-16：tunnel MuxSession 端到端测试（2026-11-15）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 背景：`api-coverage.md` 显示 tunnel 覆盖率 **47.55%**（143 API / 68 引用），
> 全库唯一 < 50%；缺口集中在 `MuxSession`、配置访问器、`Hello/HelloAck`。
> 基线 HEAD `a8e8017`；新增测试提交 `9231e6b`。

## 1. 为什么先做 MuxSession

`grep -rn MuxSession tests/` 在改动前**零命中**——会话层（握手、开流、数据面、
GOAWAY、关闭）完全没有直接测试，只通过 `TunnelClient/TunnelServer` 端到端间接触达
（覆盖不到 `DetachConn`、`WaitHelloAck` 拒绝分支、`draining` 状态等）。

## 2. 新增测试（`tests/tunnel/test_mux_session.cpp`）

5 个场景（本地回环 TCP 对 + 手工服务端 HELLO/HELLO_ACK 握手）：

| 场景 | 覆盖点 |
|---|---|
| `TestHandshakeAndBidirectional` | `Create`、`SendPayload(kHello)`、`Start`、`WaitHelloAck`、`hello_ack`、`OpenStream`、`MuxStream::Write/Read`、单流双向 64 KiB 逐字节校验 |
| `TestConcurrentStreams` | 3 条流并发（3 线程交错写 32 KiB）、`streams_total`、按流校验（不串流） |
| `TestGoAway` | `SendGoAway` → 本端 `draining()`、`OpenStream()==nullptr`、对端轮询进入 `draining` |
| `TestShutdownWakesReader` | `Shutdown` 唤醒阻塞 `Read`（count==0 + EOF）、`peer_closed()`、`alive()` |
| `TestLifecycleAndStats` | `DetachConn`、`conn()`、`streams_active`、`bytes_in/out`、重复 `Start` 失败、`Stop` 后 `SendPayload` 失败、`Create(nullptr)` 返回 null、`Stop` 幂等 |

统计：**62 checks**。测试纯 ASCII（符合新测试规范），无临时目录（全内存/回环）。

## 3. 验证

```bash
# 构建（独立 build .build-p204，Release/Ninja）
cmake -B .build-p204 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
      -DGO2CPP_WITH_BENTO=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_TLS=OFF
ninja -C .build-p204 go2cpp_mux_session_test -j8
./.build-p204/go2cpp_mux_session_test     # 期望：checks=62 failures=0
```

- **稳定性**：连跑 3 次均 `62 checks / 0 failures`；
- **变异验证**：把 `MuxSession::SendGoAway` 的 `m_draining.store(true, ...)`
  去掉 → `TestGoAway` 2 处断言变红（`draining()`、`OpenStream()==nullptr`）；
  还原后**必须 touch 源文件**（ninja 按 mtime 判定，`copy2` 保留旧 mtime 会不重编）
  → `62 checks / 0`（绿）。这证明断言真的能抓到行为退化。

## 4. 覆盖率：估算 47.55% → 约 61%（**未重扫**）

估算方法：`MuxSession`/`MuxStream` 公开接口中被本测试直接引用的约 **20 个**
（Create/Start/WaitHelloAck/OpenStream/AllocateStreamId 未用/SendPayload/
SendData 未用/SendGoAway/draining/Shutdown/Stop/alive/conn/last_rx_ms/
streams_total/streams_active/bytes_in/bytes_out/hello_ack/DetachConn/
set_on_raw_open 未用 + MuxStream 的 Read/Write/Close 未用/id/peer_closed/
bytes_in/bytes_out）。按 143 API 计：`(68+20)/143 ≈ 61.5%`。

**局限（必须如实读）**：
- `api-coverage` 的扫描器是**一次性脚本**（未入库），本轮**没有重跑**；
- 上述数字是「按 API 清单计数」的估算，不是扫描器输出；
- 目标是 60%+，估算刚过线，**建议下一轮重建扫描器后复核**（否则可能仍 < 60%）。

## 5. 残余缺口（未覆盖，供下一轮）

1. `SendData`（批量 writev 数据面）与 `with_checksum=true` 路径；
2. raw 流：`AllocateStreamId`/`SendOpenRaw`/`set_on_raw_open`/`DetachConn` 后的
   裸 TCP 数据通道；
3. 心跳超时（`idle_timeout_ms` 到期 → Shutdown）与 PING/PONG；
4. 队列溢出（`recv_queue_cap` 小 + 大流量 → `FailStream`）；
5. 配置访问器（`MuxConfig` 默认值边界）与 `Hello/HelloAck` 畸形载荷（部分由
   `test_tunnel.cpp` 的协议用例覆盖）。

## 6. 结论

- P2-16：**测试侧闭环**（MuxSession 从零测试到 62 checks / 5 场景 / 变异红-绿）；
- 覆盖率：**估算 61%，未重扫**——不宣称「已达标」，下一轮以扫描器为准；
- 新增文件：`tests/tunnel/test_mux_session.cpp`、`cmake/Go2CppTunnel.cmake` 注册
  ctest `mux_session`（LABELS tunnel，TIMEOUT 300）。

## 7. 覆盖率重扫（2026-11-16，扫描器重建）

原 api-coverage 扫描器未入库，本轮重建一个**最小近似扫描器**（Python 正则）：
- 范围：`include/go2cpp/tunnel/*.hpp`（5 个头）；
- 候选 API：函数/方法声明名（正则，过滤 if/for/return 等噪声与 `<3` 字符名），
  **145** 个；
- 引用统计：`tests/**/*.cpp` 词边界出现，**89** 个被引用；
- **覆盖率 61.38%**（89/145），达到 ≥60% 目标。

与旧报告（143 API / 68 引用 = 47.55%）对比：候选数相近（145 vs 143），
引用 +21（主要来自本轮新增的 `test_mux_session.cpp`）。

**口径局限（如实）**：正则近似，未复刻原扫描器的 namespace/详细语义；
重载只计一次；可能含少量非公开符号或漏掉宏生成的声明。结论按「近似复核」
使用，不作为精确门禁。

## 8. 结论更新

- P2-16：**关闭**——MuxSession 从零测试到 62 checks/5 场景/变异绿-红-绿；
  重建扫描器实测覆盖率 **61.38% ≥ 60%**（近似口径，已注明）。
