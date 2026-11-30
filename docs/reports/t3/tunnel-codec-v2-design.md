# tunnel 协议 v2：多态 Codec（AEAD）设计与迁移

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `8889c9b`；本文只做设计，行号均在本 HEAD 上经 grep 核对
- 问题来源：`docs/reports/t3/tunnel-security.md:19`（S-04，P0「HELLO 内明文 token」）、`:42`（P0 建议「协议 v2 删除 HELLO 明文 token」）

## 1. 目标与非目标

**目标**：① **token 不上明文线**——HELLO 载荷在 wire 上恒为 AEAD 密文，当前明文出口是 `src/tunnel/client.cpp:582`（`hello.token = m_config.token`，`:586` 编码发送）；② **可演进**——codec 以 `id` 标识，算法可换，**不动 12B 帧格式**（`include/go2cpp/tunnel/protocol.hpp:15-19`、`:113`）与 `FrameSpec`（`frame_codec.hpp:187`，入口 `protocol.hpp:222`）；③ **fail-closed**——未知 `codec_id`、解密失败、缺密钥一律断开，**任何情况不回退明文**。

**非目标**：不替换 TLS、不做通用隧道加密（v2 只覆盖 HELLO 与可选 HELLO_ACK，DATA 面仍由链路层/`--tls` 负责，`client.cpp:49-53`）；不引入 PKI/证书；不改 mux 复用与并发模型。

## 2. 现状分析（file:line）

| 事实 | 证据 |
|---|---|
| 帧头 12B（`magic/version/type/flags/length`，无 CRC）；`FrameType`：HELLO=1/HELLO_ACK=2/OPEN=3/DATA=4/CLOSE=5/CHALLENGE=8/AUTH=9 | `protocol.hpp:15-28`、`:113`、`:116-127` |
| HELLO 载荷 `ver(2) flags(4) sub_len(1) sub local_port(2) token_len(2) token`；首字段是 `U16(version)` ⇒ **载荷首字节恒为 `0x01`** | `protocol.hpp:36`、`src/tunnel/protocol.cpp:258-268` |
| `Hello::token` 明文成员，上限 256B | `protocol.hpp:234`、`:108`、`protocol.cpp:265` |
| 握手时序 S→C CHALLENGE(16B) → C→S AUTH(16B tag) → C→S HELLO → S→C HELLO_ACK | `src/tunnel/server.cpp:2420-2427`、`:2437-2449`、`:2477-2482`；`client.cpp:501-545`、`:565-586` |
| 服务端**在 HELLO 之前**已通过挑战应答拿到 `tenant`（含 `psk`）；`AuthenticateTenant` 遍历全部 tenant 不提前 break | `server.cpp:2380-2389`、`:2443` |
| token 现仅用于认证与 data 连接绑定（「token 已在上一步用 PSK 验证」） | `server.cpp:2485`；绑定比对 `:2618`、`:2623` |
| 可复用 AEAD `AeadSeal/AeadOpen`：key 32B / nonce 12B / tag 16B；HKDF 派生 `DeriveSessionKey`/`DeriveSessionKeyWithX25519` | `include/go2cpp/bento/net/crypto.hpp:64-70`、`:191`、`:198`、`:215`、`:225` |
| 可复用 64 位滑窗重放防护；已有「HELLO 尾追加 32B X25519 公钥」先例 | `crypto.hpp:244-268`、`:14-21`、`:103-107` |

**为什么「只在 HELLO 前加 TLS」不可行**（TLS 在 Linux 侧确已可用：`client.cpp:49-53`、`client_main.cpp:280-299`）：
1. TLS 是**部署期开关**（`GO2CPP_TUNNEL_TLS*`），默认不开；内网/反代终止/自签场景一关，token 立刻明文——协议层保证不能依赖部署动作。
2. Windows 侧 TLS 是 stub（`docs/reports/t3/tunnel-tls.md:12`：`_WIN32` 或 `GO2CPP_WITH_TLS=0` 时 `CreateClient` 返回 nullptr），同一协议在 Windows 客户端上无 TLS 可用。
3. TLS 需要 CA/证书/主机名；自建常只有 IP 无域名证书，`--tls-ca` 手工分发只是把 PKI 问题平移。
4. TLS 终止在服务端进程内：`hello.token` 仍是内存明文并进 `Emit`/排障输出（`:2485` 一带）。

## 3. 设计

### 3.1 `IWireCodec` 接口

```cpp
struct WireFrame { FrameType type; std::uint32_t seq; std::vector<std::uint8_t> payload; };

class IWireCodec {
 public:
  virtual ~IWireCodec() = default;
  virtual std::uint8_t id() const noexcept = 0;        // wire 上的 codec 标识
  virtual std::size_t overhead() const noexcept = 0;   // 每帧额外字节（seq+tag）
  virtual bool Encode(const WireFrame& frame, std::vector<std::uint8_t>* out,
                      ErrorPtr* err) = 0;
  virtual bool Decode(const std::uint8_t* bytes, std::size_t length,
                      WireFrame* frame, ErrorPtr* err) = 0;
};
```

与提议的 `Encode(frame,out)/Decode(bytes,frame)/id()/overhead()` 一致，仅按项目 loose-api 纪律补 `ErrorPtr*`（`protocol.hpp:270-281`）：业务路径必须带诊断，解码失败要能区分「id 未知 / tag 失败 / 长度不符」。

### 3.2 实现族

| codec | id | overhead | 说明 |
|---|---|---|---|
| `PlainCodec` | `0x80` | 0 | 原样透传 v1 HELLO 体；仅 `--allow-plain-token=1` 与灰度期用 |
| `ChaCha20Poly1305Codec` | `0x81` | 16（+4 若带 seq） | 复用 `AeadSeal/AeadOpen`（`crypto.hpp:191/198`） |
| 预留 | `0x82–0xFF` | — | 未来算法替换 |

密钥来源二选一（开关显式选择，不隐式混用）：
- **派生 A（默认，v2 必做）**：`K = HKDF-SHA256(ikm=psk, salt=challenge16, info="go2cpp-tunnel-hello-v2"||方向字节)`。客户端 `m_psk` 来自 `DerivePsk(token)`（`protocol.hpp:444`）；服务端命中租户后取 `tenant->psk`（`server.cpp:2380-2389`）。**零新增信任材料**。
- **派生 B（可选，v2.1）**：服务端 X25519 公钥内置客户端 + 客户端临时密钥，复用 `DeriveSessionKeyWithX25519`（`crypto.hpp:225`）与 `:103-107` 的公钥布局先例；提供前向保密，但见 §3.5 的鉴别缺陷。
- **独立 info 域**：不复用 bento 的 `"BENTO-X25519-001"`（`crypto.hpp:222`），避免跨协议域混淆。

### 3.3 协商（wire 布局）

```
HELLO payload (v2 信封):
  +0  codec_id  u8      0x80 | id，bit7=1 表示 v2 信封
  +1  flags     u8      bit0=seq 存在；bit1=HELLO_ACK 也加密；bit2..7 保留(0)
  +2  seq       u32 LE  仅 codec≠Plain 且 flags.bit0（HELLO 单帧，seq 固定 0）
  +6  body      bytes   AEAD 密文；明文 = v1 HELLO 体（protocol.cpp:258-268）
```

- **AAD** = `codec_id || flags || seq || challenge[0..8) || subdomain 提示`：把本次挑战绑进认证，跨连接重放必失败。
- **为什么 codec_id 必须置 bit7**：v1 HELLO 首字节是 version 低字节，`protocol.cpp:258` 先写 `U16(version)`，当前恒为 `0x01`。若 v2 用 `0x01` 当 ChaCha 的 id，服务端无法区分「老客户端明文」与「新客户端密文」，会把密文当明文解出垃圾 token（静默错解，比拒绝更糟）。置 bit7 后 v1 值域 `0x00–0x7F` 与 v2 `0x80–0xFF` 不相交，判别只需 `payload[0] & 0x80`。
- **服务端分派**（插在 `server.cpp:2472-2482` 的 `frame.type != kHello` 判断之后、`DecodeHello` 之前）：`bit7==0` → v1 明文，`--allow-plain-token` 为假则计数 + `Emit("plain token rejected")` + `Shutdown`，**不回 HELLO_ACK**（不给未认证对端能力探测）；`bit7==1` → 按 id 查注册表，**未注册 id 直接 Shutdown，绝不 Plain 兜底**；AEAD 打开失败与「未知 id」同 reason、同量级耗时（防 oracle，与 `:2380-2389` 同风格）。
- **降级防护**：服务端不做协商降级；中间人删首字节会使 payload 变成 v1 布局，在 `--allow-plain-token=off` 下必被拒——fail-closed 成立。

### 3.4 密钥派生与 nonce

- `HKDF-SHA256(psk, salt=challenge, info=域串)` → 32B key + 4B `nonce_prefix`，一次连接一次派生，不跨连接缓存。
- HELLO nonce(12B) = `nonce_prefix(4) || challenge[0..8)`；每连接每方向只用一次 ⇒ **无 nonce 复用**，唯一性来自 16B 挑战（`protocol.hpp:173`、`server.cpp:2420-2427`）。
- 若将来扩到 DATA 面：必须显式单调 counter + `ReplayWindow`（`crypto.hpp:244-268`），**禁用时间窗**（时钟回拨会开洞）；该扩展不在 v2 范围。

### 3.5 握手顺序：两个方案

现状 CHALLENGE → AUTH → HELLO → HELLO_ACK（§2 表）。

**方案 a（推荐）：PSK 先认证，再用派生密钥加密 HELLO**——时序完全不变、**零新增 RTT**：AUTH 通过后服务端已持 `tenant->psk`（`server.cpp:2380-2389/2443`），客户端 AUTH 后持 `m_psk`，双方立刻派生 `K_hello` 加密 HELLO，HELLO_ACK 可选加密（`flags.bit1`）。
- 优点：不改 RTT、不新增信任材料、与 token 派生 PSK 同一信任根（`protocol.hpp:444`）、老客户端天然可判别（bit7）、Windows 可用（不依赖 TLS stub）、实现面最小。
- 缺点：无前向保密（PSK 泄漏则历史流量可解）；token 弱则密钥弱——现状既有的信任模型，不因 v2 变差。
- 前提已满足：`AuthenticateTenant` 命中后才知道 psk，天然是「先认证、后解密」。

**方案 b：服务端 X25519 公钥内置 + ClientKey/ServerKey**——HELLO 带客户端临时公钥，HELLO_ACK 回 `ServerKey`，`K = HKDF(ECDH)`（复用 `crypto.hpp:103-107/225`）。
- 优点：前向保密；不依赖 PSK 保密性。
- 缺点：① **内置公钥无法鉴别服务端**——主动 MITM 可替换成自己的公钥，除非再叠签名/PKI，安全性最终仍回落 PSK；② 服务端公钥轮换 = 重新分发所有客户端；③ 临时私钥生命周期与清零（`crypto.hpp:207`）需额外实现与测试；④ HELLO_ACK 需扩字段，老服务端无法解析。

**结论：v2 选方案 a（必做）**；方案 b 的 X25519 作为 v2.1 可选叠加——a 的 `K_hello` 再混入 ECDH 共享密钥即可。

## 4. 兼容与迁移

- **老客户端（首字节 `0x01`，无 codec_id）**：`--allow-plain-token` **默认关** → 直接断开，不回退明文；拒绝时不发 HELLO_ACK（原因对未认证对端保密），服务端审计计数保留可诊断信息。
- **灰度**：① 服务端开 `--allow-plain-token=1` 上线，同时接受 v1/v2 并按 v2 比例打点；② 客户端全量升 v2；③ 观察 7 天 v1 计数归零；④ 服务端置 `--allow-plain-token=0` 为默认；⑤ 下一大版本删除 PlainCodec 与开关。
- **回滚**：客户端 `--codec=plain` + 服务端 `--allow-plain-token=1`，纯配置回退，无需换二进制；另有一次性 `GO2CPP_TUNNEL_CODEC_V2=0` 兜底。
- **版本号不动**：`kProtocolVersion` 仍为 1（`protocol.hpp:78`）——v2 是 HELLO 载荷信封而非帧版本，改 version 会连带打断帧层校验（`protocol.hpp:57`）与老客户端。

## 5. 测试计划

- **单元**（新增 `tests/tunnel/test_wire_codec.cpp`）：roundtrip（Plain/ChaCha 各 1000 随机载荷，含空、1B、flag 组合、`kMaxTokenLen=256` 与 65536 边界）；错密钥（psk 翻 1 bit → `Decode` 必 false 且不写 out）；篡改（codec_id/flags/seq/密文/tag/AAD 各翻 1 bit，8 例全 false）；重放（同 challenge 二次 Decode 拒绝，换 challenge 因 AAD 失败）；`overhead()` 与实测长度差恒等。
- **协议**（扩 `tests/tunnel/test_tunnel.cpp`，基线 **5,501,102 checks / 0 failures**，`docs/reports/t3/tunnel-tests.md:45`）：未知 `codec_id=0x8F` → Shutdown 且无 HELLO_ACK；v1 payload 打 `--allow-plain-token=0` 被拒、`=1` 正常注册；AUTH 失败路径不泄露 codec 信息。
- **E2E**：`scripts/run_tunnel_pair.py`（工作区未提交）跑「注册 → 公网请求 → 200/502」；`ctest --test-dir .build-p204 -N` 基线 **Total Tests: 377**（实查），要求仍 377 且 tunnel 全套 0 failures。
- **性能**：`taskset -c 2` 绑核、5 轮中位 + CV；HELLO 加解密 P99 ≤50 µs，建连 TTFB 回归 **<5%**（对照 `tunnel-stress-final.md` 基线）。

## 6. 工作量与风险

| 阶段 | 内容 | 人日 |
|---|---|---|
| P1 | `IWireCodec` + `PlainCodec` + 单测 | 1.0 |
| P2 | `ChaCha20Poly1305Codec`（HKDF/nonce/AAD）+ 单测 | 1.0 |
| P3 | 服务端分派 + 客户端 `--codec` 开关 + 两处握手改造 | 1.5 |
| P4 | 协议/E2E/性能用例 + 变异 | 1.5 |
| P5 | 灰度脚本 + 运维文档 + S-04 收口 | 0.5 |
| **合计** | | **5.5 人日**（1 人；2 人并行约 3 天） |

**风险**
1. **PSK 前置依赖**：无 token 的部署无法加密 HELLO。S-02 已改 token 必填（`server.cpp:2412-2418`），但靠 `--allow-plain-token=1` 长期跑等于没修——启动日志必须显式告警。
2. **Windows 分支**：`bento/net/crypto` 在 Windows 的编译/CSPRNG/清零路径**本轮未验证**（`tunnel-tls.md:12` 已证 Windows TLS 不可用，故 Codec 是 Windows 唯一方案）；实现时先跑 Windows 单测再动协议。
3. **与 mux 交互**：HELLO 经 `MuxSession::SendPayload`（`mux.hpp:307`、`mux.cpp:727`），批量路径（`kMaxSendBatchFrames=16`，`protocol.hpp:111`）只服务数据帧；codec 状态须**首帧前绑定、绑定后不可换**，实例挂连接对象而非 `MuxSession`（control 连接会被复用）。
4. **帧长上限**：加密后 HELLO ≤ 1+1+4+(2+4+1+63+2+2+256)+16 ≈ 352B ≪ `kMaxPayload` 65536（`protocol.hpp:102`），无需改 `FrameSpec`（`frame_codec.hpp:187`，入口 `protocol.hpp:222`）。
5. **错误 oracle / 计时**：解密失败与未知 id 必须同 reason、同量级耗时。

## 7. 验收标准（可判定 checklist）

- [ ] 抓包（`tcpdump -i lo -w`）中 control 连接 HELLO 载荷内**不含** token 明文，`grep -c "<token>"` 为 0。
- [ ] `codec_id=0x8F` → 服务端 1s 内 Shutdown，无 HELLO_ACK，stderr 含 `unknown codec_id`。
- [ ] 篡改密文/tag 各 1 bit → 解密失败并断开，`codec_failures_total` +1，**未进入 Plain 路径**。
- [ ] v1 客户端 + `--allow-plain-token=off` → 被拒；`=on` → 正常注册。
- [ ] `go2cpp_tunnel_test` 0 failures，checks ≥ 5,501,102（`tunnel-tests.md:45` 基线）。
- [ ] `ctest --test-dir .build-p204 -N` → `Total Tests: 377`（不增不减）。
- [ ] 性能：HELLO 加解密 P99 ≤50 µs；建连 TTFB 回归 <5%（5 轮中位，CV <10%，绑核）。
- [ ] 变异：把「未知 id → Shutdown」改成「→ Plain」→ 对应用例必红；还原后绿。
- [ ] `tunnel-security.md` 的 S-04 标记已修，`tunnel-audit.md:40-42` 协议核对段同步更新。
