# tunnel 模块质量审查（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 开工复核 git log -1 = **826927695cc1d326af38e90175468a9ef329f93e**（2026-11-22 18:30，≥8269276）；**收尾时 HEAD 已到 0891cb9**（见下方并发说明）。
> 验证构建 `.build-audit-t3`（Release，63 目标 0 error），WSL2 12 核 / 12 GB；下列数字全部在 **8269276 + 干净工作树**上实测。
> 只读审查：未改 src/include/tests/cmake；压力脚本临时放 `/tmp` 与 `E:\tmp`，用完已删。
>
> **并发修改说明（必读）**：收尾复核时 HEAD 已前进到 `0891cb9`（18:42，他人提交：新增
> `docs/modules/tunnel-quickstart.md`、重写 `tests/tunnel/run_pair.py`、net.cpp errno 文本），且工作树有他人未提交改动
> （`server.{hpp,cpp}` 握手中连接登记、`bench_tunnel.cpp` +149 行、`net.cpp`）。本报告证据与二进制绑定 8269276，
> `server.cpp` 行号以 8269276 为准（函数名不变）；T-09/T-12 已按 0891cb9 现状修正。

## 1. 结论：能用，但只在「单机演示 + 低并发」区间能用

- **能做对的部分**：帧格式/CHALLENGE→AUTH→HELLO→HELLO_ACK 握手/token 鉴权/子域与路径路由/404 透传/
  重连退避/GOAWAY drain 均与文档一致；配对启动 **200 + 本地 404 透传**全过；Linux 单流 **2183 MiB/s**
  （直连 2724，开销 **1.25×**）、1472 请求 10.75 GB **完整性 0 失败**；100 轮 × 8 并发混合压测 0 错；
  5 次重连后 server fd/线程稳定 7/7；`Stop()` 0.16 s。
- **不能用的部分**：**默认配置 300 并发就有 55% 连接被重置**（1000 并发 66.5%）；**路径模式 HEAD 请求
  永久占用一条流 + 6 条线程**（100 s 0 释放，最终 256 流耗尽、全站 503）；Windows raw 半开连接无超时。
- **一句话**：tunnel 不是「功能没实现」，而是「**默认可靠性 + 产品化入口 + 证据可信度**」三处系统性欠账
  （§4）。这解释了「别人说做得不好、不用我们的东西」——对方很可能在 300 并发或一个 HEAD 探针上就否掉了。

## 2. 缺陷表（P0–P3，file:line + 证据）

| ID | 级 | 位置 | 证据（本 HEAD 实测） | 影响 |
|---|---|---|---|---|
| T-01 | **P0** | `src/tunnel/server.cpp:401-490`（ResponseCompletionGuard 只按 Content-Length 计数）、`:1384`（仅路径模式启用）、`:1174`（只拒 CONNECT，HEAD 直通） | 路径模式发 50 个 HEAD 并保持连接：t=10/30/60/100 s **closed=0/50**，server 恒定 **307 线程 / 57 fd**；客户端关闭后才回落到 7/7 | HEAD/304 等「有 Content-Length 但无 body」的响应永不完成；一个每分钟 1 次的探针约 4.3 h 耗尽默认 256 流，之后所有请求 503。**无自愈** |
| T-02 | **P0** | `include/go2cpp/tunnel/client.hpp:76`（默认 128）vs `server.hpp:79`（默认 256）；`src/tunnel/client.cpp:678-688`（超 `128+32` 直接 `stream->Close()`，无 HTTP 响应） | 默认两端 300 并发：**200×128 + 503×8 + RemoteDisconnected×164**；500 并发：128+61+311；1000 并发：214+121+665。两端均设 `--max-streams 2000` 后 1000 并发 **1000/1000 全 200** | 默认值不一致 + 超限静默断连（无 503、无日志、无指标）。1000+ 并发只有 21% 成功 |
| T-03 | **P1** | `src/tunnel/server.cpp:1838-1872`（`Spawn()` 用 detached thread，`catch (...)` 只回滚计数、**丢弃 task**） | 高并发时连接被 accept 后立即关闭；catch 分支不写日志/不计数。调大上限后消失 → 证明存在线程创建失败路径 | 资源不足时表现为「连接被重置」，运维无任何线索；与 T-02 叠加放大断连率 |
| T-04 | **P1** | `src/tunnel/server.cpp:874`（每公网连接 1 线程）、`src/tunnel/client.cpp:696`（每流 1 线程）+ RelayPipe 2 读 2 写 1 watchdog | 1000 并发：server 峰值 **4705 线程 / 497 MB**、client **2473 线程 / 264 MB**；100 并发 607 线程。`ulimit -u=47805`，1 万并发需 ~4.7 万线程 | 无连接池/异步 IO，容量线性于线程；1000 并发已接近单机极限，1 万并发必崩 |
| T-05 | **P1** | `src/tunnel/client.cpp:838-878`（idle watchdog **只在 `SplicePipe` 分支**）、`src/tunnel/server.cpp:1603-1606`（server raw splice 无超时） | Windows 走 `RelayBytes` 分支，无空闲看门狗；Linux server raw 流也无 idle 超时 | 半开连接（对端进程被 kill / NAT 静默丢包）永久占用线程 + 2 个 fd，直到进程退出 |
| T-06 | **P2** | `tests/tunnel/bench_tunnel.cpp:204-266`（`failure` 出参未传）、`:469`（只打印 round） | MSVC 复跑 3 次：run1 `failures=0` rc=0；run2 `failures=2`（仅 tunnel）；**run3 `failures=3`，stderr 同时出现 `direct single failed round=0` 与 `tunnel single failed round=0`** | 失败原因不可见；但直连（不经隧道）同样失败 → **0.07% 不是隧道特有缺陷**（§6） |
| T-07 | **P2** | `src/tunnel/server.cpp:1418`（`queue_cap=512 KiB`）vs `docs/modules/tunnel.md:247`（写 256 KiB）；`include/go2cpp/tunnel/protocol.hpp:29`（HELLO `flags(2)`）vs `src/tunnel/protocol.cpp:259`（`U32`，4 B）及 `docs:108`（flags(4)） | 代码/文档三处互相矛盾；`docs:304` 称无 Content-Length 的响应「90 s 心跳超时释放」，实测心跳每 15 s 刷新 `m_last_rx_ms`，**idle 永不触发**（正是 T-01 的机制） | 外部读者按文档推理会得出错误结论；SRE 无法据此定容量 |
| T-08 | **P2** | 连续 1000 并发压测 | 3 轮后 server RSS **269→272→276 MB**（client 88→98→99 MB），fd/线程已归位；无下降 | 长期运行的内存不归还（arena 碎片），高频压测下有缓慢增长风险 |
| T-09 | **P2** | `docs/modules/tunnel.md` §4（8269276 无 launcher；0891cb9 新增 `docs/modules/tunnel-quickstart.md` 但主文档未链接）、`tests/tunnel/run_pair.py`（Python 脚本）、`scripts/run_tunnel_pair.py`（工作树**未提交**） | `tunnel-server` 单跑**不是失败**：实测打印「已启动/公网地址/提示」并前台阻塞，SIGTERM 优雅退出；门禁单跑 TIMEOUT 是「把长驻服务当短命 exe」；client 单跑 15 s 后 rc=1。0891cb9 的 quickstart 已能「一条命令」自动发现 build/选端口/起两端/curl 验证，但**入口是 Python 脚本而非 `tunnel up` 子命令**，且要求用户装 Python | 8269276 时新手第一步就卡住；0891cb9 缓解了「一条命令」，但产品化仍未完成（C++ CLI 无 quickstart、主文档无入口链接） |
| T-10 | **P3** | `src/tunnel/protocol.cpp:605-617`（子域只允许小写字母/数字/连字符） | `--subdomain Shop` 只回 `rejected: invalid subdomain`，不说明规则 | 可诊断性差（大写、下划线、>63 字符都是静默拒绝） |
| T-11 | **P3** | `src/tunnel/server.cpp:1485-1488` | 相邻两段「已读走的 HTTP 头…」注释重复 | 代码可读性 |
| T-12 | **P3** | `docs/reports/t3/tunnel-pair.md:9`（称 run_pair.py「未提交」）vs `git log` 91371a5 已提交；`user/deep/14-tunnel.md:50` 称 `user/docs:183` target 写法错；`docs/modules/tunnel-quickstart.md:14` / `docs/modules/tunnel.md:141` 用 `--target tunnel-server` | 实测 Ninja 下 `--target tunnel-server` **可用**（ninja 规则名即产物名），Makefile 生成器下 target 实为 `tunnel_server`、会失败——文档未注明生成器；deep 文档行数/行号（client.cpp 522 vs 实际 889 行）全部过时 | 文档可信度受损；换生成器即「按文档跑不通」 |

**协议正确性逐条核对**（无 P0/P1 落空）：12 B 帧头/`TUNL`/version 1 与 `FrameCodec` 一致；HELLO 载荷
`ver(2) flags(4) sub(1+len) local_port(2) token(2+len)` 与代码一致；PSK=SHA-256(token)、挑战/应答、
无 token 全零挑战正确；路径/Host 两种路由与 502/503/504 语义正确；404 由本地后端透传（run_pair 实测
`/shop/missing → 404`）。**唯一「文档说支持」的落空是 T-07 的 90 s 释放，以及 §5「子域名模式没有这个
限制」的暗示**——子域名模式确实按连接复用流（实测 3 个 keep-alive 请求 `streams=1`），但 HEAD 在该模式
仍要等浏览器关连接才释放。

## 3. 六维核验摘要

| 维度 | 结论 | 关键证据 |
|---|---|---|
| 协议正确性 | 通过（文档 1 处失真） | 握手顺序、鉴权、路由、404 透传、错误码均实测一致；T-07 |
| 可靠性 | 不通过（高并发/HEAD/半开） | T-01/02/03/05；100 轮×8 并发无挂起，fd 无泄漏 |
| 易用性 | 部分通过（0891cb9 后） | 两二进制、无配置文件、无 C++ CLI quickstart、无 TLS、无 `--version`；0891cb9 的 Python quickstart 能一条命令跑通；错误信息已可诊断（`Connection refused`、`unauthorized invalid token`，`Unknown error` 已由 c178e32 修掉） |
| 性能 | 数据面达标，容量不达标 | Linux 1.25×开销、0 完整性失败；MSVC 0.07% 失败含直连（T-06），非隧道特有 |
| API/文档一致性 | 部分不通过 | 协议/CLI 示例可跑（run_pair 全过）；T-07/T-12 的过时点 |
| 竞品对比 | 明确落后 | §5 |

## 4. 为什么别人不用：三条主因

1. **默认可靠性撑不过真实流量**：默认配置 300 并发即 55% 连接重置（T-02），一个 HEAD 探针就能把流占满
   （T-01），每流 5 线程的模型让 1000 并发吃掉 4705 线程/497 MB（T-04）。对方在 demo 里试一次「压一下」
   就会得到「这东西不能用」的结论，且我们的日志/指标不会告诉他为什么（T-03/T-06）。
2. **没有「一条命令」的产品入口**：ngrok 是 `ngrok http 8080`；frp 是 frps/frpc + 一份 toml（含 TLS、
   dashboard、热重载）。我们是两个裸二进制 + 8 个必填参数 + 无配置文件 + 无 launcher（配对脚本只在
   `tests/`，且 `scripts/` 版本未提交），公网侧明文 HTTP（无 TLS），出问题只能自己读 1844 行 server.cpp。
3. **文档与证据不可信**：同一份协议在两处写 `flags(2)`/`flags(4)`、队列 256/512 KiB、90 s「会自动释放」
   实际永不释放；性能章混用 11-03 历史值与 11-17 复跑值；C21 把 **C1 relay 的「88 s 提前结束 / >40 min
   挂起」** 错记到 tunnel 头上（`ISSUES-LEDGER.md:12` 是 C1 relay，`:42/:135` 才是 C21）；0.07% 失败连续
   3 次复测仍红却记为「flaky 不修」。外部团队无法据此建立信任。

## 5. 与 ngrok / frp 的差距清单

| 能力 | 本模块 | frp | ngrok | 差距性质 |
|---|---|---|---|---|
| 交付形态 | 2 个 exe，无配置文件 | frps/frpc + ini/toml/yaml，热重载 | 单 agent + 云托管，`ngrok http 8080` | 产品化（P1） |
| TLS | ❌ 公网明文（文档建议 nginx 反代） | ✅ frpc↔frps TLS/mTLS、HTTPS 端口复用 | ✅ 边缘自动 HTTPS | 安全硬伤（P1） |
| UDP / P2P / 插件 | ❌ 只做 HTTP 路由 + TCP 字节流 | ✅ UDP/STCP/XTCP、插件、连接池、健康检查、dashboard | ✅ TCP/TLS/UDP、流量检查/回放 | 功能面（P2） |
| 多租户/配额 | ⚠️ 单 token 全局、同名子域可抢占 | ✅ 多用户、按用户配额 | ✅ 账号/用量 | 运营面（P2） |
| 并发模型 | 每流 ~6 线程（1000 并发 4705 线程） | goroutine（KB 级/连接） | 云侧 | 架构（P1） |
| 观测 | metrics + `/__tunnel__/status` | dashboard + API | 云控制台 | 可观测（P2） |

参考：[frp README](https://github.com/TsXcd/frp)、[ngrok agent docs](https://dev-ngrok.com/docs/gateway/agent)。

## 6. C21 与 bench 专项结论

- **C21 未能复现，且历史证据错配**：100 轮 × 8 并发（8 MiB raw、chunked、slow、HEAD 混合）+ 5 次
  kill/重启 + 1000 并发短连接（10×100 全 200）+ 收尾 `Stop()` 0.16 s，**无整体挂起**。真树台账里
  「88.42 s 提前结束 / >40 min 挂起」是 **C1 `relay_lease_90s`**（`docs/reports/t3/ISSUES-LEDGER.md:12`）；
  C21 本身是「示例已回退删除、无代码留存、双进程最小复现未复现」。本轮找到了**同类可复现的挂起**：
  路径模式 HEAD 流 100 s 不释放（T-01），但它不是历史示例的同一个 bug，不能拿来给 C21 结案。
- **bench 0.07% 归因**：MSVC 3 次复跑中 run3 同时出现 `direct single failed` 与 `tunnel single failed`，
  直连路径完全不过隧道 → **测试/环境 flaky（Windows 回环 + 短连接 + 6 万 ms 写超时 + 并发），不能记作
  隧道缺陷**；但 bench 不打印 `failure` 文本（T-06），所以「到底超时还是短读」仍无法逐条定性——这是
  测试可观测性缺陷，不是产品缺陷。

## 7. 改进路线（按优先级 + 工作量）

| 优先级 | 动作 | 工作量 |
|---|---|---|
| **P0** | 修 T-01：响应完成检测补 HEAD/204/304（无 body 时头结束即完成），并给「无 Content-Length」响应加连接级 idle 上限（别依赖 session idle） | 1–2 人日 |
| **P0** | 修 T-02：server/client 默认 `max-streams` 统一（建议都 256），客户端超限一律回 503 而非 `Close()`，并打 WARN + `streams_rejected_total` 指标 | 0.5 人日 |
| P1 | T-03：`Spawn()` 失败回 503 + 日志 + 指标，禁止静默丢弃 task | 0.5 人日 |
| P1 | T-04：引入线程池或每流复用（先做「流处理放进固定 worker 池」），把 1000 并发的线程数压到 ≤ 2×核数 | 5–10 人日 |
| P1 | T-05：Windows `RelayBytes` 补 idle 看门狗；server raw splice 加 stream 级超时 | 0.5 人日 |
| P2 | 产品化：把 0891cb9 的 quickstart 收进 C++ CLI（`tunnel up --local 8080`），`tunnel --config tunnel.toml`；提交 `scripts/run_tunnel_pair.py` 并在 `docs/modules/tunnel.md` §4 链接 quickstart | 2–3 人日 |
| P2 | TLS：frpc↔frps 的 TLS/mTLS（复用 bento TLS 或 OpenSSL），公网侧终结；至少给「反代 + HSTS」的部署模板 | 3–5 人日 |
| P2 | T-06/T-08：bench 打印 failure 原文；压测后 `malloc_trim` 或改用 jemalloc/arena 复位（先量化 24 h 斜率） | 1 人日 |
| P3 | T-07/T-09/T-10/T-12：一次文档核对（flags/队列/90 s/launcher/行号） | 1 人日 |

## 8. 复跑命令（本 HEAD）

```bash
cd /UserData/CodexWorkSpace/Go2cpp && cmake -S . -B .build-audit-t3 -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C .build-audit-t3 tunnel-server tunnel-client bench_tunnel go2cpp_tunnel_test go2cpp_mux_session_test go2cpp_tunnel_api_test
ctest --test-dir .build-audit-t3 -R 'tunnel|mux_session' --output-on-failure   # 3/3 通过
python3 tests/tunnel/run_pair.py --build-dir .build-audit-t3                   # PASS（200 + 404）
./.build-audit-t3/bench_tunnel 5 4                                             # 1472 请求 / 0 失败 / 1.25×
```
