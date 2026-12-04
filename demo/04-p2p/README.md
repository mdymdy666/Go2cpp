# demo 04 · P2P 公网穿透实验台（端口 30304）

> 一句话：用 Go2Cpp 基座 `src/p2p` 的 **真实 STUN / ICE / TURN / UDP transport**，
> 在单机上把「公网映射 → 候选收集 → UDP 打洞 → 中继兜底 → NAT 分类」完整跑一遍，
> 并通过暗色 Web 页面实时展示每一步的地址、RTT、包数与成功率。

- 目录：`demo/04-p2p/`
- 端口：**30304**（只占这一个 TCP 端口；STUN/TURN 的临时 UDP 端口由内核分配）
- 代码量：**4,761 行 C++**（`.cpp` + `.hpp`，`wc -l` 见 §B.7）
- 依赖：`go2cpp_p2p`（STUN/ICE/TURN/transport）、`go2cpp_platform`、`Threads`
- 不修改 `src/**`、`include/**`；所有协议实现均调用基座，demo 里**没有**重写 STUN/TURN

本文分两大部分：

- **A. 如何运行**：保姆级命令、每个按钮的预期、停止与排障；
- **B. 讲解意义**：这个 demo 证明了基座什么能力、对应哪些基座文件、设计取舍与工业对标。

---

# A. 如何运行（保姆级）

## A.1 前置条件

| 项目 | 要求 | 说明 |
|------|------|------|
| 操作系统 | WSL2 / Linux | `http_server.cpp`、`nat_sim.cpp` 用 POSIX socket / `getifaddrs`；Windows 原生未验证 |
| 编译器 | 支持 C++17 的 GCC/Clang | 基座与 demo 都按 C++17 编译 |
| CMake | ≥ 3.20 | 根工程要求 |
| 端口 | TCP **30304** 空闲 | 只监听这一个端口 |
| 回环地址 | `127.0.0.1` 与 `127.0.0.2` 都可 bind | NAT 分类需要 primary/alternate 两个 STUN 地址；Linux 默认整个 `127.0.0.0/8` 在 `lo` 上 |
| STUN 服务器 | **不需要外部 STUN** | demo 在进程内起真实 `StunServer`（primary `127.0.0.1`、alternate `127.0.0.2`） |
| TURN 服务器 | **不需要外部 TURN** | demo 在进程内起真实 `RelayServer` |
| 外网 | 可选 | 只有「公网只读探测」需要能连 `8.148.80.173:30003`；离线时用 `--skip-probe` |

确认自己在真树（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本，旧副本没有 `src/`）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
pwd                 # /UserData/CodexWorkSpace/Go2cpp
ls src/p2p          # 必须能看到 stun_client.cpp / turn_server.cpp 等
ls demo/04-p2p      # 必须能看到 main.cpp / ui_html.hpp 等
```

如果 `ls src/p2p` 报 `No such file or directory`，说明走错了目录，先回到真树再继续。

## A.2 编译（完整可复制）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 配置：根 CMakeLists 已注册 demo/04-p2p
cmake -S . -B .build-gmp -DGO2CPP_BUILD_DEMOS=ON

# 2) 只构建 demo04 及其依赖（不跑全量构建）
cmake --build .build-gmp --target demo04_p2p -j4
```

成功时最后几行：

```text
[100%] Building CXX object demo-04-p2p/CMakeFiles/demo04_p2p.dir/netinfo_card.cpp.o
[100%] Linking CXX executable demo04_p2p
[100%] Built target demo04_p2p
```

产物固定在：

```text
.build-gmp/demo-04-p2p/demo04_p2p
```

自检「0 error / 0 warning」：

```bash
touch demo/04-p2p/*.cpp demo/04-p2p/*.hpp
cmake --build .build-gmp --target demo04_p2p -j4 2>&1 | grep -Ei 'error|warning' \
  && echo "有告警/错误，见上" || echo "0 error / 0 warning"
```

> 本 demo 使用 `-Wall -Wextra` 编译；2026-12-04 在 HEAD `32f1c270` 上实测 0 warning。

常见编译问题：

| 现象 | 原因 | 处理 |
|------|------|------|
| `No rule to make target 'demo04_p2p'` | 主构建还没 configure，或根 CMake 没注册 `04-p2p` | 重新执行 A.2 的第 1 步 |
| `Cannot find source file: main.cpp` | 目录不完整 / 走错旧副本 | `ls demo/04-p2p/main.cpp` 确认 |
| 链接错误 `undefined reference to go2cpp::p2p::...` | 没链接 `go2cpp_p2p` | 确认使用的是 `demo/04-p2p/CMakeLists.txt` |

## A.3 运行 + 浏览器

### A.3.1 前台运行（推荐第一次）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
./.build-gmp/demo-04-p2p/demo04_p2p
```

预期 stdout：

```text
============================================================
 Go2Cpp demo 04 · P2P 公网穿透实验台
   本机:   http://127.0.0.1:30304/
   公网:   /demo/04/（反向代理到本进程）
   健康:   http://127.0.0.1:30304/health
   卡片:   stun / candidates / punch / turn / nat / netinfo
   停止:   Ctrl+C 或 SIGTERM（优雅关闭 worker 与 socket）
============================================================
```

### A.3.2 后台运行（配合脚本、截图）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
nohup ./.build-gmp/demo-04-p2p/demo04_p2p --port 30304 \
  > /tmp/demo04.log 2>&1 &
echo $! > /tmp/demo04.pid
sleep 1
curl -s http://127.0.0.1:30304/health    # 期望输出 ok
```

### A.3.3 浏览器地址

| 入口 | 地址 | 说明 |
|------|------|------|
| 本机 | <http://127.0.0.1:30304/> | 默认，直接可用 |
| 反向代理前缀 | `http://127.0.0.1:30304/demo/04/` | 服务端会剥掉 `/demo/04` 前缀，本地也能验 |
| 公网网关 | `https://8.148.80.173:30001/demo/04/` | **需要网关先把 `/demo/04/` 反代到本机 30304**；2026-12-04 实测该前缀返回 `404`（尚未注册），注册后才可用 |

公网网关不可用时的替代方案（二选一）：

```bash
# 方案 1：在能访问 8.148.80.173 的机器上做 SSH 本地转发
ssh -L 30304:127.0.0.1:30304 <user>@8.148.80.173
# 然后浏览器打开 http://127.0.0.1:30304/

# 方案 2：临时监听 0.0.0.0（仅受控网络；页面无鉴权）
./.build-gmp/demo-04-p2p/demo04_p2p --host 0.0.0.0 --port 30304
```

打开后首屏应看到：顶部「P2P 公网穿透实验台」、6 张暗色卡片、每张卡右上角「运行」按钮、
顶部「一键全跑 / 重置结果 / 公网只读探测」。页面每 500 ms 自动刷新，不需要手动 F5。

如果只看到「正在连接 demo04 服务…」，按 A.5.3 排查。

## A.4 每个按钮点下去会看到什么

### A.4.0 顶部「一键全跑」

- 行为：把 6 张卡按固定顺序加入单 worker 队列：
  `STUN → 候选 → 打洞 → TURN → NAT → 本机网络信息`。
- 预期：
  - 顶部「完成进度」从 `0 / 6` 递增到 `6 / 6`；
  - 每张卡状态依次变为 `运行中` → `完成`；
  - 全程约 **2–5 秒**（NAT 卡最慢，约 1.8–3.0 秒）；
  - 无红色「失败」状态；
  - 顶部出现 **「一键全跑汇总」表**（本 demo 增强项）：
    - 表头固定为 `场景 | 结果 | 耗时 | 摘要`；
    - 6 行分别对应 6 张卡，结果为「成功 / 失败」，耗时是该卡本次运行的毫秒数；
    - 表尾「合计（串行执行）」给出 6 张卡耗时之和；
    - 右上角显示「第 N 次 · HH:MM:SS.mmm · 6 张卡 / 串行」，N 是本次进程内点击「一键全跑」的次数。
- 注意：卡片串行执行，避免 STUN/TURN/NAT 同时抢临时端口；点一次即可，重复点击不会重复入队。
- 失败排查：若某卡显示「失败」，点开该卡日志看最后 3 行；`/api/state` 的 `error` 字段是同一段文本。

### A.4.1 STUN 卡「运行」→ 看什么

预期结果表（端口与事务 ID 每次不同，结构固定）：

| 项目 | 预期 |
|------|------|
| 本地 UDP socket | `127.0.0.1:<随机>` |
| XOR-MAPPED-ADDRESS | 与本地 socket **相同**（本机无 NAT） |
| 映射 == 本地？ | `是` |
| Binding 事务 ID | 8 位十六进制 + `…` |
| 响应属性数量 | 4–5 |
| XOR 解码结果 | 与映射地址相同 |
| NAT 内网 socket | `127.0.0.1:<另一个随机端口>` |
| NAT 公网映射 | 与内网 socket **端口不同**（NAT 改写生效） |
| 映射是否改写 | `是` |
| alternate 映射 | 有（说明 `127.0.0.2` 可用） |
| 服务器累计请求/响应 | 均 > 0（本机实测 4 / 4） |

指标徽章：`本机映射`、`模拟公网映射`、`STUN 请求数`、`STUN 响应数`。
日志最后应有 `NAT 后映射：内网=… → 公网=…`。

失败排查：若提示 `alternate 不满足` 或 `127.0.0.2` 绑定失败，见 A.5.2。

### A.4.2 候选卡「运行」→ 看什么

- 结果表至少 8 行（host 6 + srflx 1 + relay 1，host 数量随网卡变化）：
  - `host` 行：优先级 `2130706431`（type pref 126）；
  - `srflx` 行：优先级 `1694498815`（type pref 100）；
  - `relay` 行：优先级 `16777215`（type pref 0）；
  - 排序必须 **host > srflx > relay**。
- 指标：`候选总数`、`host / srflx / relay`（三项都 > 0）、`信令文本`、`往返解析=一致`。
- 日志会打印完整 `g2p2-candidates/1` 文本，最后一行是 `ParseCandidates` 回来的数量。

失败排查：若 `relay=0`，看日志里的 `RelayClient::Allocate 失败: …`。

### A.4.3 打洞卡「运行」→ 看什么

结果表 4 行（直连 A/B + 弱网 A/B）：

| 场景 | Peer | 本地候选 | 远端候选 | 检查 发/收/成功 | RTT | 对端观察地址 | pair 状态 |
|------|------|----------|----------|------------------|-----|--------------|-----------|
| 直连 | A | `127.0.0.1:pa` | `127.0.0.1:pb` | 至少 `1 / 1 / 1` | < 1 ms | `127.0.0.1:pb` | `selected` |
| 直连 | B | `127.0.0.1:pb` | `127.0.0.1:pa` | 至少 `1 / 1 / 1` | < 1 ms | `127.0.0.1:pa` | `selected` |
| 弱网 | A | `127.0.0.1:pc` | `127.0.0.1:pd` | 至少 `1 / 1 / 1` | 约 20–60 ms | `127.0.0.1:pd` | `selected` |
| 弱网 | B | `127.0.0.1:pd` | `127.0.0.1:pc` | 至少 `1 / 1 / 1` | 约 20–60 ms | `127.0.0.1:pc` | `selected` |

**必须满足的两个方向性检查**（verify 会断言）：

- A 的「本地候选」= B 的「远端候选」，A 的「远端候选」= B 的「本地候选」；
- 同一行里「本地」和「远端」端口必须不同（防止把请求发回自己的 socket 的「自环假成功」）。

指标：`直连打洞=成功`、`弱网打洞=成功`、`检查总数`、`成功检查`、`弱网转发/丢弃`。

日志（本 demo 增强项：逐步骤记录）：

```text
A 收到对端候选: cand host 2130706175 127.0.0.1:37076 ...
B 收到对端候选: cand host 2130706431 127.0.0.1:51270 ...
直连：A 127.0.0.1:51270 ↔ B 127.0.0.1:37076（直连 loopback）
A → 127.0.0.1:37076 Binding Request tx=b0138b33 priority=2130706431 USE-CANDIDATE
B → 127.0.0.1:51270 Binding Request tx=f3fbaee0 priority=2130706175
A ← 127.0.0.1:37076 Binding Request tx=f3fbaee0，已回 Binding Success Response
B ← 127.0.0.1:51270 Binding Request tx=b0138b33 USE-CANDIDATE，已回 Binding Success Response
B 收到 USE-CANDIDATE（来自 127.0.0.1:51270）
B ← 127.0.0.1:51270 Binding Response tx=f3fbaee0，RTT 0.03 ms，检查成功
A ← 127.0.0.1:37076 Binding Response tx=b0138b33，RTT 0.05 ms，检查成功
直连：检查发/收/成功 = 2 / 2 / 2，最大 RTT 0.05 ms
```

> 两个 Peer 是同一进程里的两个真实 UDP socket；候选通过 `LoopbackSignaling` 交换，
> 检查包是真实 STUN Binding（含 ICE 属性），响应由 `BuildBindingSuccessWire` 构造。

### A.4.4 TURN 卡「运行」→ 看什么

结果表：

| 阶段 | 端点 / 值 | 结果 |
|------|-----------|------|
| RelayServer | `127.0.0.1:<port>` | 成功（控制面监听地址） |
| Allocate A | `127.0.0.1:<relayA>` | 成功 |
| Allocate B | `127.0.0.1:<relayB>` | 成功 |
| A → B（Send/Data） | `relayA → relayB` | 成功（30 B） |
| B → A（Send/Data） | `relayB → relayA` | 成功（30 B） |
| 服务器统计 | `alloc=2 c2p=2 p2c=2` | 采集成功 |

指标：`A 中继端点`、`B 中继端点`、`A→B RTT`、`B→A RTT`、`中继转发`、`当前 allocation`。
日志最后一行应是 `RelayServer stats：alloc=2 c2p=2 p2c=2 dropped=0`。

失败排查：`Allocate 失败` 时看日志的 `status=…`；loopback 正常时应为 2 个 allocation。

### A.4.5 NAT 卡「运行」→ 看什么（最值得看）

第一张表 4 行（分类结果）：

| NAT 行为 | 检测结果 | 期望 | 判定 |
|----------|----------|------|------|
| 全锥形 FullCone | `FullCone` | `FullCone` | 一致 |
| 受限锥形 Restricted | `RestrictedCone` | `RestrictedCone` | 一致 |
| 端口受限 PortRestricted | `PortRestrictedCone` | `PortRestrictedCone` | 一致 |
| 对称型 Symmetric | `Symmetric` | `Symmetric` | 一致 |

第二张表 4 行（真实打洞，不是查表）：

| NAT 行为 | 尝试次数 | 直连成功 | 成功率 |
|----------|----------|----------|--------|
| 全锥形 | 3 | 3 | 100% |
| 受限锥形 | 3 | 3 | 100% |
| 端口受限 | 3 | 3 | 100% |
| 对称型 | 3 | **0** | **0%** |

指标：`分类一致=4 / 4`、`锥形直连成功=9 / 9`、`对称型直连成功=0 / 3`、
`TURN 兜底建议=Symmetric 必须走中继`。

**为什么 Symmetric 是 0**：对称 NAT 对「每个目标」分配不同外部端口。对端从 STUN
服务器学到的映射地址只对 STUN 服务器有效，拿它去打洞必然打空；这就是 TURN 存在的理由。

**重要如实说明**：本卡的 NAT 是 demo 内置的**用户态模拟 NAT**（`nat_sim.cpp`），
不是宿主/云厂商的 NAT。它用于稳定复现四类 NAT 行为并验证分类算法，
不能用来测量你所在容器/云主机的真实 NAT 类型。详见 A.5.6。

### A.4.6 本机网络信息卡「运行」→ 看什么

- 结果表列出 `lo`、`eth0`、`docker0`、`br-…` 等接口（WSL 实测 7 条地址）；
- 指标：`hostname`、`kernel`、`接口 / 地址`、`P2P host 候选`（WSL 实测 6 个）；
- 最后一行固定是 `— / TCP / 8.148.80.173:30003 / 生产 TCP ICE 端口`；
- 日志最后一行：`生产 TCP ICE 目标 8.148.80.173:30003 仅做只读 connect，不发送应用数据`。

### A.4.7 顶部「公网只读探测」

- 目标：`8.148.80.173:30003`（生产 TCP ICE 隧道端口）；
- 行为：TCP `connect`，握手成功后**立刻 close**；`bytes_sent=0`，不发送任何应用数据；
- 预期面板：`TCP 已连接 · 8.148.80.173:30003 · connect 约 50–60 ms · 本地 172.x.x.x:<port> · 对端 8.148.80.173:30003 · 发送 0 字节`；
- 失败时：面板变红并显示 `connect: Connection timed out` 等错误；不影响其它卡。

### A.4.8 顶部「重置结果」

清空所有非运行中卡片的表、日志、指标、公网探测结果与「一键全跑汇总」表（`run_all_count` 归零）；
不会停止服务、不会关端口；正在运行的卡继续跑完。

## A.5 停止 / 清理 / 常见问题

### A.5.1 停止

```bash
# 前台：Ctrl+C（SIGINT）
# 后台：按 pid 精确停止
kill -TERM "$(cat /tmp/demo04.pid)"

# 或先查 pid 再 kill
ss -ltnp | grep 30304
kill -TERM <pid>
```

- 收到 SIGINT/SIGTERM 后：HTTP accept 线程退出 → worker join → 所有
  STUN/TURN/NAT 的 socket 由 RAII 关闭 → 打印 `[demo04] 已退出`。
- **不要** `pkill -x demo04_p2p`（可能误杀别的 demo/agent 进程）。
- 若进程已僵死，再 `kill -9 <pid>`；端口会随进程退出释放。

清理临时文件（如果按 A.3.2 后台运行）：

```bash
rm -f /tmp/demo04.log /tmp/demo04.pid
```

### A.5.2 `bind 127.0.0.2:0 失败`

NAT 分类需要 `primary=127.0.0.1`、`alternate=127.0.0.2` 两个地址。Linux 通常整个
`127.0.0.0/8` 都在 `lo` 上；若容器/WSL 禁止绑定 `127.0.0.2`：

```bash
ip addr show lo          # 应看到 127.0.0.1/8
python3 - <<'PY'
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind(("127.0.0.2", 0))
print("ok", s.getsockname())
PY
```

失败时：NAT 卡会明确报「STUN 服务器缺少 alternate」，STUN 卡自动降级为单地址并写日志。

### A.5.3 页面一直显示「正在连接 demo04 服务…」

1. `curl -s http://127.0.0.1:30304/health` 是否返回 `ok`；
2. 服务 stdout 是否打印 `[http] GET /api/state -> 200`；
3. 浏览器控制台是否有 CORS/404；
4. 反向代理场景检查 `/demo/04/api/state` 是否可达（本服务支持带/不带前缀，且不重写也能工作）；
5. 页面是否被浏览器缓存：强制刷新（Ctrl+Shift+R）。

### A.5.4 30304 被占用

```bash
ss -ltnp | grep 30304 || true
# 精确停止占用者（不要 pkill -x）
kill -TERM <pid>
```

或换端口：`./demo04_p2p --port 30305`（verify 默认 30304，换端口后要加 `--base-url`）。

### A.5.5 公网探测失败

- 该检查依赖生产 `8.148.80.173:30003` 可达；WSL 的网络策略/公司防火墙可能拦截；
- 失败只影响「公网只读探测」面板，不影响 STUN/候选/打洞/TURN/NAT；
- 先用 `nc -vz 8.148.80.173 30003` 或 `curl -v telnet://8.148.80.173:30003` 验证网络；
- `python3 scripts/verify_demo04.py --skip-probe` 可在离线环境跳过这一组检查。

### A.5.6 NAT 探测在容器 / 云主机里可能不准（如实）

- 本 demo 的 STUN 服务器、TURN 服务器、两个 Peer 全部在**本机 loopback**；
- NAT 分类的对象是 `nat_sim.cpp` 的**用户态模拟 NAT**，不是宿主 NAT；
- 因此页面里的映射地址显示为 `127.0.0.1:<port>`，不会出现云主机的公网 IP；
- 在 WSL2 / Docker / 云主机里运行，结果**仍然可复现**，但它证明的是
  「分类算法对四类 NAT 行为判定正确」，不是「当前宿主 NAT 是哪一类」；
- 想测真实 NAT：需要把 STUN 服务器部署在公网、客户端在 NAT 后运行，并让候选
  收集走真实网卡。当前 demo 未内置这种部署模式（见 §B.6 未做项）。

### A.5.7 卡片运行失败怎么看

- 卡片顶部红色状态 + `summary` 以「失败：」开头；
- 卡片日志最后几行包含具体错误（`StunServer::Start`、`Allocate`、`bind` 等）；
- `/api/state` 里对应卡的 `error` 字段是同一段文本，便于脚本断言；
- HTTP API 速查见 §A.6。

## A.6 HTTP API（供 curl / verify 脚本）

| 方法 | 路径 | 说明 |
|------|------|------|
| GET | `/` | 暗色仪表盘（本机实测 25,402 字节） |
| GET | `/health` | `ok` |
| GET | `/api/state` | 全量 JSON 快照（6 张卡 + `public_probe` + summary + `run_all_count/run_all_at`） |
| GET | `/api/cards` | 卡片静态列表 |
| GET | `/api/run?card=stun` | 入队一张卡；`card ∈ stun,candidates,punch,turn,nat,netinfo` |
| GET | `/api/run_all` | 一键全跑 |
| GET | `/api/reset` | 清空结果与 `run_all_count` |
| GET | `/api/public_probe` | 只读 TCP 探测生产端口（同步，最长 2 s） |

示例：

```bash
curl -s http://127.0.0.1:30304/ | wc -c
# 25404（本机实测，随 UI 文本变化）

curl -s http://127.0.0.1:30304/api/run?card=stun
# {"ok":true,"queued":"stun"}

sleep 1
curl -s http://127.0.0.1:30304/api/state | head -c 800
# {"ok":true,"port":30304,...,"run_all_count":0,"run_all_at":"",...,"cards":[...]}

curl -s http://127.0.0.1:30304/api/public_probe
# {"ok":true,"target":"8.148.80.173:30003","connected":true,"connect_ms":55.685,
#  "local":"172.17.211.143:56594","remote":"8.148.80.173:30003",
#  "bytes_sent":0,"error":"","note":"只做 TCP connect，不发送应用数据"}
```

## A.7 一键验收

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/verify_demo04.py
```

- 若 30304 没服务：脚本自动拉起 `.build-gmp/demo-04-p2p/demo04_p2p`，跑完 SIGTERM；
- 若 30304 已有服务：复用，不杀（并打印提示）；
- 最后一行固定为 `checks=60 failures=0`（2026-12-04 实测）。

常用参数：

```bash
# 指定可执行文件
python3 scripts/verify_demo04.py --binary ./.build-gmp/demo-04-p2p/demo04_p2p

# 验已运行的服务，不自动拉起
python3 scripts/verify_demo04.py --base-url http://127.0.0.1:30304

# 外网不可达时跳过生产端口探测（其余检查仍执行）
python3 scripts/verify_demo04.py --skip-probe

# 保留脚本拉起的进程（调试）
python3 scripts/verify_demo04.py --keep
```

验收覆盖（60 项，摘要）：

- 首页/前缀/状态 JSON/404/非法卡片；
- STUN 映射、XOR 行、响应属性数、NAT 改写、服务器计数；
- 候选三类数量、优先级降序、信令往返；
- 打洞直连/弱网成功、**两侧候选互不相同（防自环）**、逐步骤日志、候选交换日志；
- TURN 双向 Send/Data、60 字节流量、Allocate/stats 日志；
- NAT 4/4、锥形 9/9、Symmetric 0/3、四类日志；
- 网卡表 lo/eth0、host 候选数；
- 公网 TCP connect、0 字节、connect 耗时；
- 一键全跑 6/6、run_all_count、每卡耗时、页面汇总表容器；
- 收尾状态可读。

## A.8 最短排障命令清单

```bash
# 编译
cmake --build .build-gmp --target demo04_p2p -j4

# 健康
curl -s http://127.0.0.1:30304/health

# 首屏字节数
curl -s http://127.0.0.1:30304/ | wc -c

# 看状态
curl -s http://127.0.0.1:30304/api/state | head -c 800

# 单卡
curl -s 'http://127.0.0.1:30304/api/run?card=nat'

# 全跑
curl -s http://127.0.0.1:30304/api/run_all

# 只读公网探测
curl -s http://127.0.0.1:30304/api/public_probe

# 验收
python3 scripts/verify_demo04.py --base-url http://127.0.0.1:30304
```

---

# B. 讲解意义（给面试官 / 评委）

## B.1 这个 demo 展示了基座的什么能力

一句话：**NAT 穿透的完整闭环**，而且每一层都跑在真实 socket 上，不是模拟返回值。

```text
① STUN Binding       客户端 → StunServer，拿 XOR-MAPPED-ADDRESS（公网映射）
② ICE 候选收集       host（网卡枚举）+ srflx（STUN 映射）+ relay（TURN 分配）
③ 候选交换            SerializeCandidates / ParseCandidates（g2p2-candidates/1 文本）
④ 连通性检查          A/B 互发 Binding Request（含 USE-CANDIDATE），回 Success Response
⑤ 提名与选路          IcePairController::EvaluateNomination / ConfirmNomination / Select
⑥ TURN 兜底           Allocate → Send → Data，中继双向 30 B × 2
⑦ NAT 分类           NatTypeDetector（Test I–IV）+ 四类模拟 NAT + 真实打洞成功率
```

「真实」体现在：

- STUN 报文由 `src/p2p/stun_message.cpp` 构造/解析（`BuildBindingRequestWire`、
  `BuildBindingSuccessWire`、`ParseStunMessageView`），demo 里没有手写 XOR 编解码；
- 候选优先级由 `src/p2p/candidate.cpp:212` 的 `FinalizeCandidate` 按 RFC 8445 计算；
- 打洞的 pair 状态机、提名逻辑由 `src/p2p/ice_pair.cpp` 的 `IcePairController` 承担；
- TURN 的 Allocate/Send/Data 由 `src/p2p/turn_server.cpp` + `turn_client.cpp` 实现；
- NAT 分类由 `src/p2p/stun_client.cpp:303` 的 `NatTypeDetector` 完成；
- 每个数字（映射端口、RTT、包数、成功率）都来自本次进程内的真实 UDP/TCP 交互。

对基座的意义：`src/p2p` 不是「只有单元测试的库」，它能在**一个可观测的 Web 界面**里
被完整驱动；出问题时能看到每一步的地址与包数，而不是只看到一个 `bool`。

## B.2 对应 `src/p2p/**` 与 `src/net/**` 的哪些文件 / 类（file:line）

> 行号基于 2026-12-04 真树 HEAD `32f1c270`；基座改动后可能漂移，用 `grep -n` 复核。
> 「demo 调用点」列给出 demo 内真正发起的行号，便于逐行对照。

| 基座文件:行 | 基座 API | demo 调用点（file:line） |
|-------------|----------|--------------------------|
| `include/go2cpp/p2p/endpoint.hpp:45` | `Endpoint`（Parse/Loopback/FromSockaddr/AddressBytes） | 所有卡；`demo_state.cpp:436,445` |
| `src/p2p/endpoint.cpp:46` | `Endpoint::Parse` | `stun_card.cpp`、`turn_card.cpp` 的 127.0.0.2 |
| `include/go2cpp/p2p/transport.hpp:88` | `UdpTransport` / `DatagramTransport` / `EnumerateLocalAddresses` | `candidate_card.cpp:103`、`netinfo_card.cpp:188` |
| `src/p2p/transport.cpp:71` | `UdpTransport::Start`（bind / 缓冲区） | 所有卡的 socket 初始化 |
| `include/go2cpp/p2p/stun_message.hpp:283` | `ParseStunMessageView` | `punch_card.cpp:195` |
| `src/p2p/stun_message.cpp:1021` | `ParseStunMessageView` 实现 | 由 `punch_card.cpp` 真实链接 |
| `include/go2cpp/p2p/stun_message.hpp:293` | `BuildBindingRequestWire` | `stun_card.cpp`（`StunClient` 内部同样走它） |
| `include/go2cpp/p2p/stun_message.hpp:303` | `BuildBindingSuccessWire` | `punch_card.cpp:206` |
| `src/p2p/stun_message.cpp:1123` | `BuildBindingSuccessWire` 实现 | 打洞卡回检查响应 |
| `include/go2cpp/p2p/stun_message.hpp:346` | `BuildIceBindingRequestWire` | `punch_card.cpp:174` |
| `src/p2p/stun_message.cpp:1177` | `BuildIceBindingRequestWire` 实现 | 打洞卡发 ICE 检查 |
| `include/go2cpp/p2p/stun_client.hpp:44` | `StunClient::Binding/Exchange` | `stun_card.cpp:128`（候选卡）、`nat_sim.cpp:478-483` |
| `src/p2p/stun_client.cpp:183` | `StunClient::Binding` 实现 | STUN 卡 / 候选卡 / NAT 打洞 |
| `src/p2p/stun_client.cpp:85` | `StunClient::Exchange` 实现 | STUN 卡的属性/事务 ID 演示 |
| `include/go2cpp/p2p/stun_client.hpp:132` | `NatTypeDetector` | `nat_sim.cpp:430` |
| `src/p2p/stun_client.cpp:303` | `NatTypeDetector::Detect()` | NAT 卡 Test I–IV |
| `include/go2cpp/p2p/stun_server.hpp:66` | `StunServer` | `stun_card.cpp:55/63`、`candidate_card.cpp`、`nat_sim.cpp` |
| `src/p2p/stun_server.cpp:325` | `StunServer::Start` | 起真实 STUN responder |
| `include/go2cpp/p2p/candidate.hpp:66` | `Candidate` | 候选卡 / 打洞卡 |
| `src/p2p/candidate.cpp:212` | `FinalizeCandidate`（RFC 8445 优先级） | `candidate_card.cpp:113,138,174` |
| `src/p2p/candidate.cpp:237` | `SortCandidatesByPriority` | `candidate_card.cpp:184` |
| `include/go2cpp/p2p/candidate.hpp:97` | `SerializeCandidates` | `candidate_card.cpp:222` |
| `include/go2cpp/p2p/candidate.hpp:107` | `ParseCandidates` | `candidate_card.cpp:224`、`punch_card.cpp` |
| `include/go2cpp/p2p/signaling.hpp:55` | `LoopbackSignaling` | `punch_card.cpp:132` |
| `src/p2p/signaling.cpp:59` | `LoopbackSignaling::CreatePair` | 打洞卡交换候选 |
| `include/go2cpp/p2p/ice_pair.hpp:297` | `IcePairController` | `punch_card.cpp:314` 起 |
| `src/p2p/ice_pair.cpp:175` | `IcePairController::AddPair`（4 参重载） | `punch_card.cpp:340,344` |
| `src/p2p/ice_pair.cpp:258` | `OnCheckSucceeded` | `punch_card.cpp:248` |
| `src/p2p/ice_pair.cpp:380` | `EvaluateNomination` | `punch_card.cpp:374` |
| `src/p2p/ice_pair.cpp:93` | `ComputePairPriority` | 打洞卡 pair 优先级 |
| `include/go2cpp/p2p/turn.hpp:80` | `RelayServer` | `turn_card.cpp:61`、`candidate_card.cpp` |
| `include/go2cpp/p2p/turn.hpp:130` | `RelayClient` | `turn_card.cpp:86-87`、`candidate_card.cpp:165` |
| `src/p2p/turn_server.cpp:636` | `RelayServer::Start` | `turn_card.cpp:64` 前 |
| `src/p2p/turn_client.cpp:203` | `RelayClient::Allocate` | `turn_card.cpp:90,93` |
| `src/p2p/turn_client.cpp:306` | `RelayClient::SendTo`（Send 封装） | `turn_card.cpp:119,139` |
| `src/p2p/turn_client.cpp:343` | `RelayClient::RecvFrom`（Data 解包） | `turn_card.cpp:123,141` |
| `include/go2cpp/net/simulated_network.hpp:114` | `SimulatedNetworkConfig`（丢包/延迟/抖动） | `punch_card.cpp:297`（弱网 2% 丢包、20 ms） |
| `include/go2cpp/net/simulated_network.hpp:174` | `SimulatedNetworkStats` | `punch_card.cpp` 的转发/丢弃统计 |
| `include/go2cpp/net/simulated_network.hpp:216` | `SimulatedNetwork`（继承 `DatagramTransport`） | `punch_card.cpp:303-304` |
| `include/go2cpp/net/simulated_network.hpp:222` | `SimulatedNetwork` 构造 | 弱网场景包装真实 UDP socket |

`src/net/**` 的使用边界（如实）：

- 本 demo **只用了** `SimulatedNetwork` 一个 `src/net` 设施，用于弱网注入；
- 真实传输、STUN、ICE、TURN 全部来自 `src/p2p/**`；
- 没有直接调用 `src/net` 的 TCP/HTTP 栈；页面 HTTP 层是 demo 自带的
  最小 POSIX 实现（`http_server.cpp`），这是为了不让 demo 依赖 runtime/ bento。

另外：

- `src/p2p/p2p_channel.cpp`（`BuildBindingSuccessWire` 调用在 `1791/1945/2037`）说明
  打洞卡使用的是与生产 `P2PChannel` 同一套 STUN 线格式；
- 本 demo **没有** 复制/重写 STUN/TURN 协议；NAT 模拟器只伪装「网络路径」，
  STUN 的请求构造、XOR 编解码、错误响应全部由 `src/p2p` 完成。

## B.3 技术难点与设计取舍

### B.3.1 候选优先级：为什么 host 一定排在 relay 前面

RFC 8445 §5.1.2.1 的优先级公式：

```text
priority = (2^24) × type_preference + (2^8) × local_preference + (256 − component_id)
```

本 demo 使用的 type preference：

| 候选类型 | type_preference | 本机实测优先级 |
|----------|-----------------|----------------|
| host | 126 | 2130706431（local_pref 65535） |
| srflx | 100 | 1694498815 |
| relay | 0 | 16777215 |

含义：**能用直连就不用中继**。host 是同一网段可达的地址；srflx 是 NAT 映射地址；
relay 是 TURN 服务器分配的中继地址，带宽和延迟成本最高。`FinalizeCandidate` 负责
计算，`SortCandidatesByPriority` 负责降序排序，demo 只展示结果，不自己算优先级。

### B.3.2 打洞成功的条件

必须同时满足：

1. **候选交换双向完成**：A 拿到 B 的地址，B 拿到 A 的地址（本 demo 用
   `LoopbackSignaling`；生产用 `Signaling` 通道）；
2. **双方 NAT 允许入站**：锥形 NAT（FullCone / Restricted / PortRestricted）
   在「先出后进」的条件下允许对端包进入；对称 NAT 每个目标映射不同，通常不允许；
3. **检查包真实往返**：A→B 的 Binding Request 到达 B，B 回 Success Response 到 A；
   B→A 同理。只发不收不算成功；
4. **提名确认**：controlling 侧 `EvaluateNomination` 选出 pair，发 USE-CANDIDATE，
   controlled 侧 `OnUseCandidate` 标记 nominated，最后 `Select` 选定路径。

本 demo 把 4 步全部显式记录在日志里，verify 还会额外检查「A 的远端 = B 的本地」
且「本地 ≠ 远端」，防止出现「请求发回自己」的假成功。

### B.3.3 TURN 的带宽成本与使用边界

- TURN 中继的流量路径是 `A → TURN → B`，服务器承担**双向带宽**，延迟增加一跳；
- 本 demo 的 30 B × 2 看起来很小，但生产环境里音视频/文件传输走 TURN 会让
  服务器带宽成本线性上升；
- 因此策略是「**优先直连，TURN 兜底**」：候选排序把 relay 放最后，只有直连
  全部失败才用 relay；
- 本 demo 的 TURN 是简化实现：只有 Allocate/Send/Data，没有长期凭证、Channel、
  TCP/TLS、配额与超时回收（见 §B.6）。

### B.3.4 对称 NAT 为什么难穿透

对称 NAT 对「每个目标地址:端口」分配不同的外部映射。A 从 STUN 服务器学到的
映射 `A_pub:port1` 只对 STUN 服务器有效；当 A 向 B 发时，NAT 会分配 `port2`。
B 拿到的 `A_pub:port1` 去打洞，包会被 A 的 NAT 丢弃（映射不匹配）。端口预测
（port prediction）在多数 NAT 上不可靠，所以**对称 NAT 场景必须走 TURN**。
demo 的 NAT 卡用 0/3 的成功率把这个结论量化出来。

### B.3.5 单机 loopback 的取舍

- 优点：无需公网、结果可复现、可逐包观测、CI 可跑；
- 代价：不覆盖真实 NAT/防火墙、不覆盖跨主机 MTU/丢包、不覆盖 DHCP/多网卡切换；
- 折中：用 `SimulatedNetwork` 注入 2% 丢包 + 20 ms 延迟 + 5 ms 抖动，
  至少验证「弱网下打洞仍能完成」；用四类模拟 NAT 验证分类算法。
- 生产闭环由 `P2PChannel` 承担；本 demo 是「可观测的最小闭环」。

### B.3.6 为什么串行跑 6 张卡

- NAT 探测和 TURN 都会临时绑定 UDP 端口，并发会让结果互相污染；
- 串行让日志顺序稳定，verify 轮询状态时不会读到「一半新一半旧」；
- 代价是一键全跑需要 2–5 秒，但换来可复算的数字。

## B.4 与工业界对标（同 / 异）

| 维度 | 本 demo（Go2Cpp `src/p2p`） | libwebrtc ICE | Pion（Go） | coturn |
|------|----------------------------|---------------|------------|--------|
| STUN | RFC 5389 Binding + XOR-MAPPED + CHANGE-REQUEST | 完整 ICE STUN | 完整 ICE STUN | 作为 TURN 的 STUN 子集 |
| 候选 | host / srflx / relay，RFC 8445 优先级 | host / srflx / prflx / relay，多 component | 同 libwebrtc | 不产生候选（只中继） |
| 信令 | 进程内 `LoopbackSignaling` | 外部信令（SDP/自定义） | 外部信令 | 无 |
| 连通性检查 | 单 pair、双向 Binding、USE-CANDIDATE | 完整 checklist、多 pair、优先级排序、失败重试 | 完整 checklist | 无 |
| 提名 | aggressive（controlling 侧） | regular / aggressive 可选 | regular | 无 |
| TURN | 简化 Allocate/Send/Data，无鉴权 | 完整 TURN 客户端 | 完整 TURN 客户端 | 完整 TURN 服务端（长期凭证/TCP/TLS/配额） |
| 传输 | UDP loopback + 弱网模拟 | UDP/TCP/TLS | UDP/TCP/TLS | UDP/TCP/TLS |
| 定位 | **演示 + 可观测 + 可复算** | 生产 WebRTC | 生产 WebRTC | 生产中继 |

**相同点**：

- 线格式遵循 RFC 5389（STUN）与 RFC 8445（ICE）；
- 候选优先级公式一致；
- 打洞的基本握手一致：交换候选 → 双向检查 → 提名；
- TURN 的 Allocate/Send/Data 语义一致（RFC 5766 的子集）。

**差异（也是本 demo 的边界）**：

- 没有 trickle ICE、ICE restart、多 component、DTLS/SRTP；
- 没有 TURN 鉴权、Channel、TCP/TLS、配额；
- 没有跨主机 NAT 拓扑与真实公网 STUN/TURN；
- 单 pair 而非完整 checklist，提名策略是简化的 aggressive。

这些差异是刻意的：demo 的目标是「让基座的 P2P 能力可被看见、可被复算」，
而不是替代 libwebrtc/Pion/coturn。

## B.5 可复算的数字（本机实测，含命令）

以下数字来自 2026-12-04、HEAD `32f1c270`、WSL2 Ubuntu 24.04、`demo04_p2p` 单进程：

| 指标 | 本机实测 | 复算方式 |
|------|----------|----------|
| 候选总数 | 8（host 6 / srflx 1 / relay 1） | 候选卡指标 `host / srflx / relay` |
| 候选优先级 | host 2130706431 > srflx 1694498815 > relay 16777215 | 候选卡结果表「优先级」列 |
| STUN 请求/响应 | 4 / 4 | STUN 卡指标 `STUN 请求数` / `STUN 响应数` |
| STUN 模拟 NAT 改写 | 内网端口 ≠ 公网端口 | STUN 卡「NAT 内网 socket」「NAT 公网映射」 |
| 直连打洞 | 2 / 2 / 2（发/收/成功），RTT ≈ 0.05 ms | 打洞卡结果表 + 日志 |
| 弱网打洞 | 2 / 2 / 2，RTT ≈ 50 ms，转发 4 包 / 丢弃 0 包 | 打洞卡指标与日志 |
| TURN 中继 | relayA→relayB 30 B + relayB→relayA 30 B = 60 B | TURN 卡结果表 + summary |
| TURN 服务器统计 | `alloc=2 c2p=2 p2c=2 dropped=0` | TURN 卡日志最后一行 |
| NAT 分类 | 4 / 4 一致 | NAT 卡指标 `分类一致` |
| 锥形直连 | 9 / 9 | NAT 卡指标 `锥形直连成功` |
| 对称 NAT 直连 | 0 / 3 | NAT 卡指标 `对称型直连成功` |
| 生产 TCP 探测 | connected=true，0 字节，≈ 55 ms | `/api/public_probe` 或页面面板 |
| 首屏字节 | 25,402 | `curl -s localhost:30304/ \| wc -c` |
| 验收 | `checks=60 failures=0` | `python3 scripts/verify_demo04.py` |

复算命令（逐条可粘贴）：

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/verify_demo04.py            # checks=60 failures=0
curl -s http://127.0.0.1:30304/ | wc -c     # 25404
curl -s http://127.0.0.1:30304/api/state | head -c 800
```

## B.6 未做项与边界（如实列出）

1. **单机 loopback 实验**：STUN/TURN 服务器与两个 Peer 都在本进程/本机；
   没有连接公网 STUN/TURN 服务。公网侧只做了 `8.148.80.173:30003` 的 TCP
   只读 connect 探测。
2. **NAT 模拟器**只覆盖 RFC 4787 经典四类映射/过滤，不含端口预测、
   hairpin、ICMP、allocation 超时回收；外部 socket 绑定在 `127.0.0.1`，
   所以映射地址显示为 `127.0.0.1:<port>` 而不是公网 IP。
3. **打洞卡的两个 Peer 同进程**：用两个真实 UDP socket + `LoopbackSignaling`；
   跨进程/跨主机打洞由生产 `P2PChannel` 承担，本 demo 只做可观测的最小闭环。
4. **弱网场景**只注入 2% 丢包、20 ms 单向延迟、5 ms 抖动；不模拟带宽/乱序
   （`SimulatedNetwork` 本身支持，本卡未开启）。
5. **TURN 是简化实现**：只有 Allocate/Send/Data，没有鉴权、Channel、TCP/TLS、
   配额与 allocation 超时回收；不能当作生产 TURN 服务器使用。
6. **HTTP 层无鉴权、无 TLS、无 keep-alive**：只适合本机/受控反向代理；
   公网暴露前必须加代理层鉴权。
7. **生产 TCP 探测只 connect 不读写**：这是需求约束（只读，不发数据），
   因此不能证明隧道后面的 ICE 业务可用，只能证明 TCP 端口可达。
8. **公网网关未注册**：`https://8.148.80.173:30001/demo/04/` 在 2026-12-04
   实测返回 404，需要网关侧把 `/demo/04/` 反代到本机 30304 后才可用；
   README 不把它写成「已可用」。
9. **Windows 原生未验证**：`http_server.cpp`、`nat_sim.cpp` 使用 POSIX
   socket/`getifaddrs`；当前验收环境是 WSL2 Ubuntu 24.04。

## B.7 验收记录

```bash
cd /UserData/CodexWorkSpace/Go2cpp
wc -l demo/04-p2p/*.cpp demo/04-p2p/*.hpp | tail -1
# 4761 total

curl -s http://127.0.0.1:30304/ | wc -c
# 25404

python3 scripts/verify_demo04.py
# checks=60 failures=0
```

验证基线：

- 真树：`/UserData/CodexWorkSpace/Go2cpp`
- 分支：`feat/isolated`
- HEAD：`32f1c270`（demo 提交另行附在 commit 中）
- 环境：WSL2 Ubuntu 24.04、GCC、Unix Makefiles、Release
- 编译：`cmake --build .build-gmp --target demo04_p2p -j4`（0 error / 0 warning）
- 运行：`.build-gmp/demo-04-p2p/demo04_p2p --port 30304`
- 验收：`python3 scripts/verify_demo04.py`（复用 30304 服务）

## B.8 实现结构（便于对照代码）

```text
demo/04-p2p/
├── main.cpp              # 参数/信号/HTTP 路由/生命周期
├── http_server.{hpp,cpp} # 最小 POSIX HTTP（GET/HEAD，短连接，每连接一线程）
├── demo_state.{hpp,cpp}  # 卡片注册 + 单 worker 队列 + JSON 快照 + 公网探测 + run_all 计数
├── demo_types.hpp        # CardData / CardSink / 格式化
├── json_util.hpp         # 极简 JSON 构造器（不引第三方依赖）
├── nat_sim.{hpp,cpp}     # 四类 NAT 模拟 + NAT 分类实验 + 打洞成功率
├── stun_card.cpp         # 卡 1：STUN Binding / 模拟 NAT 映射
├── candidate_card.cpp    # 卡 2：host/srflx/relay 候选 + 优先级 + 信令往返
├── punch_card.cpp        # 卡 3：候选交换 + 逐步骤 Binding + 提名
├── turn_card.cpp         # 卡 4：Allocate/Send/Data
├── nat_card.cpp          # 卡 5：NAT 分类 + 打洞成功率
├── netinfo_card.cpp      # 卡 6：接口地址 + host 候选 + 生产 TCP 目标
├── ui_html.hpp           # 内嵌暗色 HTML/CSS/JS（无外部资源，含一键全跑汇总表）
├── CMakeLists.txt        # demo04_p2p 目标
└── README.md             # 本文件
```

线程模型：

```text
HTTP accept 线程 ──► 每连接线程 ──► 触发/读取 ──► DemoState（互斥量）
                                                   │
                                         单 worker 线程（串行跑 6 张卡）
                                                   │
                              STUN/TURN/NAT 的临时 socket（RAII 随卡释放）
```
