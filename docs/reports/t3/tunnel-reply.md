# tunnel 正式答复：关于「不用你们的东西」

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 致：反馈方；来自：tunnel 维护；2026-11-22。核对基准 `feat/isolated` @ `ca0407b`（一键回归 8/8 PASS，62.6s）。
> 数字均出自 `docs/reports/t3/`（audit / stress / stress-final / security / tls / before-after）与 `docs/modules/tunnel.md`，命令可复跑。

结论先说：你们当时的判断基本成立——四条反馈里三条是真实缺陷，一条是文档自相矛盾造成的误判。下面是已修的、没修的、和建议的用法，不辩解。

## 1. 一句话现状

Linux 单机可用：一条命令起服务 + 强制 token + control/data 链路 TLS（public 入口仍明文，公网需 nginx/caddy 终结）；
Windows 明文可用、TLS 一律 fail-closed（CLI rc=2，不静默降级）。**仍未达生产级**：缺 Windows TLS、每流线程容量、多租户隔离。

## 2. 我们已修（数字 + commit）

| 问题 | 结果 | commit |
|---|---|---|
| HEAD/304 流泄漏（探针 4.3h 耗尽 256 流） | 50×HEAD 保持 120s，活跃流 **0**（基线 50 不释放），fd/线程 7/7 | `ee7117b` |
| 默认 128/256 不一致 + 超限静默 RST | 1000 并发 **21.4% → 100%**（3000/3000；300/500 亦 100%） | `64c1cd5` |
| TLS 无性能基线 | 300×3 TLS **900/900**，P50 **97.2ms** vs 明文 **123.1ms**；P99 +3.5%（±20–50ms 噪声内） | `b63d121` |
| 压测后 client RSS 不归还 | **66.5 → 10.0MB**；60s 混合场景结束 12.8MB（−88%） | `d2773a1` |
| `Spawn()` 失败静默丢任务 | 返回 bool + `spawn_failures_total` + ERROR(errno)，public 503 / control close | `219b3d4` |
| 默认无鉴权、子域可顶替 | `--token` 必填；同名注册拒绝（`already in use`）；数据连接 session-id 绑定 | `ee7117b`、`4530831` |
| TLS 只能用环境变量 | server `--tls/--tls-cert/--tls-key/--tls-ports`、client `--tls/--tls-ca` | `aa10aa9` |
| 验证靠人肉拼命令 | `scripts/tunnel_ci.py` 一键：构建→ctest→明文/TLS→1000 并发→3 安全门禁，**8/8 PASS 62.6s** | `ca0407b` |

## 3. 为什么之前「不好用」——我们认

| 你们的反馈 | 当时的实情 | 现状 |
|---|---|---|
| A. 单跑一个二进制就失败 | server 是长驻服务，必须成对启动；新手第一步就卡住 | `run_pair.py` 一条命令自动发现 build/端口、起两端、curl 验证 |
| B. 默认没有鉴权、全明文 | 默认 token 为空 = 任何人可注册任意子域；token 在 HELLO 里明文 | token 必填 + Linux control/data TLS；**public 入口仍明文**，Windows 仍无加密（fail-closed） |
| C. 一压就崩 | 默认 1000 并发仅 **21.4%** 成功，超限直接 RST 且无日志 | 100%；超限统一 503 + 指标 + WARN |
| D. 文档自相矛盾 | flags 2/4B、队列 256/512KiB、90s「自动释放」（实际永不触发）、默认值 256/128 三处打架 | 逐条核实并修正 4 个文件（`10c2cc8`），主文档已链 quickstart |

## 4. 你们要用的话：3 步

1. **自检**：`python3 scripts/tunnel_ci.py`（Linux/WSL，实测 62.6s，8 项全绿再往下）。
2. **发布真实服务**：`python3 tests/tunnel/run_pair.py --local <port>`（自动起两端并返回公网 URL；加 `--tls` 走 TLS）。
3. **上生产**：两端显式 `--token`（必填）+ Linux 加 `--tls --tls-cert/--tls-key`；public 端口前置 nginx/caddy 做 HTTPS。

## 5. 仍不建议的场景（如实）

- **Windows 生产**：无 TLS 实现，`--tls*` rc=2、env 路径 fail-closed；仅可内网明文，公网请用 Linux 或反代。
- **>1000 并发**：每流约 6 线程，1000 并发峰值 **4633 线程 / 518.2MB**（50 并发稳态 307 线程）；容量随流数线性增长。
- **多租户隔离**：单 token 全局、无 per-token ACL/配额；一个 token 可占满 `max-registrations`。

## 6. 后续计划（工作量是估算，不是交付承诺）

1. **Windows TLS：静态 OpenSSL**（1.5–2 人日）——复用 Linux 已验证的透明层，替代当前 Schannel 骨架。
2. **T-04 线程模型**：Fiber 协程调度替代每流线程（改造中，未合入），目标线程数不随流数线性增长。
3. **多租户配额**：per-token 子域/IP allowlist + 注册/流量配额（未排期）。

复跑与原始数据：`docs/reports/t3/tunnel-{audit,stress,stress-final,security,tls,before-after}.md`、`docs/modules/tunnel.md`、`docs/modules/tunnel-quickstart.md`。
