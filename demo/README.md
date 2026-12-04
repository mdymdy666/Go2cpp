# Go2Cpp 基座能力演示套件（6 个 demo）

> 6 个独立的 C++ 演示程序，**全部调用本项目基座（`src/**`）的真实实现，无 mock**。
> 每个 demo 都是 **1 个可执行文件 + 1 个暗色 Web UI + 1 份保姆级 README**，占用独立端口 `30301–30306`。

## 一、总览

| # | demo | 端口 | 行数 | verify | 编译目标 | 本机 UI | 公网 UI | 展示的基座能力 |
|---|---|---|---|---|---|---|---|---|
| 01 | `01-gmp` | 30301 | 6,018 | 69 项 | `demo01_gmp` | http://127.0.0.1:30301/ | https://8.148.80.173:30001/demo/01/ | GMP 调度（P/M/G、runqueue、steal、park/wake）+ Fiber + `sync` 原语全套 + `std::mutex` 对比 + GMP vs bento |
| 02 | `02-mcp-monitor` | 30302 | 5,428 | 49 项 | `demo02_mcp` | http://127.0.0.1:30302/ | https://8.148.80.173:30001/demo/02/ | **C++ MCP**（`mcp_core`）+ API-key 鉴权 + tools/list/call + `-32001` + 调用历史 |
| 03 | `03-media-webrtc` | 30303 | 5,214 | 87 项 | `demo03_media` | http://127.0.0.1:30303/ | https://8.148.80.173:30001/demo/03/ | 自研 WebRTC 媒体栈：RTP/RTCP、SRTP、jitter buffer、NACK/RTX、TWCC/GCC |
| 04 | `04-p2p` | 30304 | 4,761 | 60 项 | `demo04_p2p` | http://127.0.0.1:30304/ | https://8.148.80.173:30001/demo/04/ | NAT 穿透：STUN 映射、ICE 候选、打洞、TURN 中继、NAT 类型探测 |
| 05 | `05-distributed` | 30305 | 4,924 | — | `demo05_distributed` | http://127.0.0.1:30305/ | https://8.148.80.173:30001/demo/05/ | 分布式：多节点、选主、租约、分布式锁、一致性、故障注入 |
| 06 | `06-network-storage` | 30306 | 4,562 | 76 项 | `demo06_netstorage` | http://127.0.0.1:30306/ | https://8.148.80.173:30001/demo/06/ | 网络栈（HTTP/1.1、HTTP/2、epoll 多路复用）+ 存储（SQLite 事务/WAL、自研 KV） |
| | **合计** | | **30,907** | | | | | 覆盖 GMP / MCP / media / p2p / 分布式 / 网络+存储 |

> 行数口径：各目录下 `.cpp/.hpp` 总行数（不含 README/CMake）。
> verify：`python3 scripts/verify_demo0X.py` 的 checks 数，全部 `failures=0`。

## 二、前置（一次就够）

```bash
cd /UserData/CodexWorkSpace/Go2cpp

# 1) 编译基座 + 6 个 demo（首次较慢；之后增量）
cmake -S . -B .build-gmp -DGO2CPP_BUILD_DEMOS=ON
cmake --build .build-gmp --target demo01_gmp demo02_mcp demo03_media \
                              demo04_p2p demo05_distributed demo06_netstorage -j8

# 2) 起「GMP 指标源」（demo01/02/06 会读它；30200 业务 + 30201 debug）
GO2CPP_DEBUG_HTTP_PORT=30201 setsid nohup ./.build-gmp/gmp_demo > /tmp/gmp-demo.log 2>&1 &
curl -s -o /dev/null -w '%{http_code}\n' http://127.0.0.1:30201/debug/scheduler   # 期望 200
```

## 三、逐个启动（每个一条命令）

```bash
# 01 GMP 全家桶
setsid nohup ./.build-gmp/demo01_gmp --port 30301   > /tmp/demo01.log 2>&1 &

# 02 MCP 监控（必须带 API key）
MCP_API_KEY=demo-key setsid nohup ./.build-gmp/demo02_mcp --port 30302 --no-stdio > /tmp/demo02.log 2>&1 &

# 03 媒体栈
setsid nohup ./.build-gmp/demo03_media --port 30303 > /tmp/demo03.log 2>&1 &

# 04 P2P
setsid nohup ./.build-gmp/demo04_p2p --port 30304  > /tmp/demo04.log 2>&1 &

# 05 分布式
setsid nohup ./.build-gmp/demo05_distributed --port 30305 > /tmp/demo05.log 2>&1 &

# 06 网络+存储
setsid nohup ./.build-gmp/demo06_netstorage --port 30306 > /tmp/demo06.log 2>&1 &
```
（可执行文件路径以各 demo `CMakeLists.txt` 的 `RUNTIME_OUTPUT_DIRECTORY` 为准；上面是默认输出目录。）

## 四、验收（每个 demo 一条）

```bash
cd /UserData/CodexWorkSpace/Go2cpp
for d in 01 02 03 04 05 06; do
  echo "== demo$d =="
  curl -s -o /dev/null -w '  ui=%{http_code} ' "http://127.0.0.1:303$d/"
  python3 scripts/verify_demo$d.py 2>&1 | tail -1
done
```

## 五、公共说明

- **UI**：每页暗色，**每 500ms 自刷新**，数字卡/表格/曲线/柱状图；**不白屏、无灰边**。
- **数据来源**：页面里每个数字都标注了 `src/**` 的 **file:line**；无 mock、无写死假数据。
- **公网**：`https://8.148.80.173:30001/demo/0N/`（自签证书，需已信任 CA；TLS 代理按路径分流到 3030N）。
- **停止**：`kill <pid>`（各 demo 日志在 `/tmp/demo0N.log`）。
- **截图**：`docs/demos/ui-shots/`（01/03/05/06 已抽）、各 demo 目录内 `screenshots/`（02/03/04）。
- **各 demo 的详细文档**（保姆级运行 + 讲解意义）：见 `demo/0N-*/README.md`。
