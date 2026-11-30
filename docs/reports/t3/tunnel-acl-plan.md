# tunnel per-token ACL / 多租户（C2）设计与实施计划

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 日期：2026-11-24；分支：`feat/isolated`；基线：`f446047`；状态：已实现（验证见 §6）
- 改动：`src/tunnel/server.cpp`、`src/tunnel/server_main.cpp`、`include/go2cpp/tunnel/server.hpp`、`tests/tunnel/tunnel_features.inc`

## 1. 问题

现状只有单个 `--token`（全实例共享）：任何持 token 者都能注册任意子域，
且无法限制「客户端从哪来」「访客从哪来」。`/__tunnel__/status` 已限制为
loopback-only，但**租户数据面没有任何 per-token 作用域**。

## 2. 工业界参照（设计依据）

| 参照 | 本项目采用的语义 |
|---|---|
| nginx `http_access_module` 的 `allow/deny` | `cidr:` 规则 = 来源 IP 允许列表，按规则逐条匹配，无命中即拒绝；per-location 作用域对应 per-token |
| libcurl `CURLOPT_PROXYAUTH` / `CURLOPT_HTTPAUTH` | **凭证与认证方式分离**：token（PSK 挑战应答）是凭证，ACL 是独立授权策略，规则里不再混入认证方式 |
| Kubernetes Ingress / Traefik `ipWhiteList` | CIDR 列表 + **默认拒绝**；未配置该维度则不限制（维度可选） |
| 多租户 API key 实践（per-key policy） | 每个 token 一张**独立**规则表，不共享；重复 token 视为配置错误拒绝加载 |

## 3. 配置

```
--token-acl "token1=cidr:10.0.0.0/8,domain:*.example.com;token2=cidr:192.0.2.0/24"
--acl-file <path>      同格式；换行或 ';' 分隔；'#' 开头整行注释；≤1 MiB
--acl-default-allow    无规则租户默认放行（默认拒绝）
```

- ACL 模式可省略 `--token`（租户凭据由 ACL 定义）；若同时给出，`--token`
  必须出现在 ACL 中——**拒绝隐式「管理员旁路」**。
- `--token-acl` 与 `--acl-file` 互斥；两者都无为旧单 token 模式。
- 分隔符取条目中**最后一个 `=`**；规则值不含 `=`，token 本身不应含 `=`。

## 4. 规则语义（逐条可验收）

1. **认证**：AUTH tag 用每个租户的 PSK 逐一验签，命中者即该连接租户；
   遍历全部租户不提前 break，避免握手耗时泄露 token 位置。
2. `cidr:<CIDR>`（v4/v6，可重复）：控制连接、数据连接、公网访客来源 IP
   都校验；无 cidr 规则 = 该维度不限制；有规则但全部不匹配 = 拒绝。
   IPv6 建议写 `cidr:[::1]/128`（`cidr:::1/128` 也接受，前者更易读）。
3. `domain:<pattern>`（可重复）：控制连接注册子域时校验；同时匹配短名
   `<sub>` 与 `<sub>.<--domain>`；`*.example.com` 按 nginx 语义匹配一个或
   多个左侧标签（`a.example.com`、`a.b.example.com`），不匹配裸
   `example.com`；精确主机名只匹配自身；`*` 匹配全部；未配 `--domain`
   时 FQDN 模式匹配不到（只能写短名或 `*`）。
4. **默认策略**：租户**零规则 = 拒绝**（`--acl-default-allow` 可放开）；
   未列出的 token 没有 PSK，认证阶段即拒，默认放行也不能绕过。
5. **作用域**：注册路径（`HandleControl` + `Register` 双闸）与公网路径
   （`HandlePublic`）都检查；公网拒绝返回 **HTTP 403**，注册拒绝返回
   `HELLO_ACK(kRejected)` 并带 `ACL:` 原因。
6. **会话身份**：session id 改为「注册租户 token + 子域」派生；数据连接
   明文 token 兼容路径只认**该隧道归属租户**的 token。

## 5. 实现位置

- `server.hpp`：`TunnelServerConfig{token_acl, acl_file, acl_default_allow}`；
  `TunnelAclCidr` / `TunnelAclTenant`；`Entry::tenant`；`m_tenants`。
- `server.cpp`：ACL 文本/文件解析、CIDR 与 domain 匹配、`AuthenticateTenant`
  （多 PSK）、三处判定、指标 `go2cpp_tunnel_acl_denied_total`。
- `server_main.cpp`：三个 CLI 参数 + 失败关闭校验（互斥、空 ACL、`--token`
  未列出、文件不可读都拒绝启动）。
- **兼容性**：未配置 ACL 时构造一条 `acl_governed=false` 的 synthetic 租户，
  认证与转发路径完全保持旧单 token 行为（无规则判定）。

## 6. 验证

- 单测（`tests/tunnel/tunnel_features.inc`，`go2cpp_tunnel_test`）：
  tokenA（127/8）上线且公网 200；tokenB（10.99/16）被拒；domain 通配
  （多级后缀）与精确匹配；零规则默认拒绝 + `--acl-default-allow` 放行；
  未列出 token 拒绝；`--acl-file`（注释/空行/多行）；公网 IPv6 访客 403；
  配置错误（坏 CIDR/未知规则/重复 token/空 ACL/双配置）全部失败关闭。
- 回归：`tests/tunnel/run_pair.py`（旧单 token 端到端，不启用 ACL）。
- 构建：独立 `.build-acl-c2`，`ninja -j4` 单 target，逐项跑测试。

## 7. 限制与后续

- 多租户认证是 O(租户数) 次 AEAD 验签/握手；租户数 >100 时建议协议增加
  key-id 前缀（本次不改协议，保持客户端兼容）。
- 规则为启动期只读；热更新需重启（后续可复用 `config/watch`）。
- `domain` 只约束「注册哪个子域」，不替代公网 CIDR；要限制访客必须写 `cidr`。
