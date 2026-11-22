# Go API 补齐路线图（可审计）

> 基线：真树 `/UserData/CodexWorkSpace/Go2cpp`（**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本），分支 `feat/isolated`，HEAD `28941c8`（`git log -1` 复核，在 `2914a62` 之后；`src/ include/ scripts/` 本轮未改）。
> 数据：`python3 scripts/go_api_coverage.py --json out.json`（Go 1.27.1）逐符号 JSON 聚合；口径为「同名声明」，异名等价物不计（见 `go-api-coverage.md` §1）。
> 本文所有计数都由该 JSON 复算；A/B/C 分类与工作量是**本轮判断**，含假设，不是承诺。

## 0. 结论（先看这 5 条）

1. **现状**：API 20.39%（677/3320）、核心 24.55%（618/2517）、Top20 加权 28.48%（501/1759）；缺失 **2643**。
2. **80% 全 API 计数上可达、工程上不可行**：A+B 全做完也只有 **79.91%**（2653/3320），差 3 个符号；严格 80% 需 **+1979**，约 **325–670 人日**（不含测试/文档），3 人 **6–12 个月**。
3. **硬上限 65.3%**：15 个零覆盖包占 1152/3320=34.7%；只要有一个仍是 0，全量上限就是 65.30%。15 包全做满也只到 **55.09%**，还差 24.9pp。
4. **现实目标（1–2 周，2–3 人并行）**：A 类别名/常量/薄封装 680 + `sync/atomic` 94 = **+774 → 43.7%**（核心 41.8%，Top20 加权 59.1%）。
5. **中期目标（1–2 月）**：再加 unicode 码表 312 + `net/http`/`os`/`time` 核心 B 子集 150 = **+462 → 57.6%**（核心 48.9%，Top20 加权 67.6%）。

## 1. 基线（脚本 JSON 复算，可复跑）

| 口径 | 数值 | ≥80% |
|---|---:|---|
| API（677/3320） | 20.39% | 否 |
| 核心 func/type/method（618/2517） | 24.55% | 否 |
| Top20 加权（501/1759） | 28.48% | 否 |
| 包级（37/52） | 71.15% | 否（且不是符号口径） |
| 测试引用（585/677） | 86.41% | 仅测试侧，不能当 Go 覆盖 |

- 零覆盖包 15 个：`sync/atomic` `log/slog` `encoding/json` `encoding/xml` `crypto/tls` `net/url` `net/textproto` `regexp` `runtime` `runtime/debug` `os/exec` `os/user` `text/template` `unicode` `mime/multipart`。
- `docs/reports/api-coverage.md` 的 73.71% 是「项目 API 被测试引用」，与本口径不可互换，不作为 80% 证据。

## 2. 缺口 Top20（按 `权重 × 缺失` 降序）与 A/B/C 分类

A=可直接映射（改名/别名/机械常量/代码生成，无新算法）；B=需实现；C=不打算做（整包，667 个）。
本表「Top20」是按 score 选出的 20 个包，与 §1「Top20 加权」的固定 20 包（`go-api-coverage.md` 的 TOP20）不是同一集合，两者不可交叉引用。

| # | 包 | 缺失 | A | B | C | 权重 | score |
|---:|---|---:|---:|---:|---:|---:|---:|
| 1 | `net/http` | 266 | 122 | 144 | 0 | 5 | 1330 |
| 2 | `net` | 200 | 20 | 180 | 0 | 4 | 800 |
| 3 | `os` | 152 | 92 | 60 | 0 | 5 | 760 |
| 4 | `reflect` | 154 | 30 | 124 | 0 | 4 | 616 |
| 5 | `crypto/tls` | 168 | 0 | 0 | 168 | 3 | 504 |
| 6 | `time` | 89 | 49 | 40 | 0 | 5 | 445 |
| 7 | `sync/atomic` | 94 | 0 | 94 | 0 | 4 | 376 |
| 8 | `encoding/json` | 65 | 39 | 26 | 0 | 5 | 325 |
| 9 | `database/sql` | 105 | 0 | 0 | 105 | 3 | 315 |
| 10 | `unicode` | 312 | 312 | 0 | 0 | 1 | 312 |
| 11 | `log/slog` | 136 | 0 | 0 | 136 | 2 | 272 |
| 12 | `runtime` | 66 | 0 | 0 | 66 | 4 | 264 |
| 13 | `strings` | 48 | 10 | 38 | 0 | 5 | 240 |
| 14 | `math` | 49 | 21 | 28 | 0 | 4 | 196 |
| 15 | `regexp` | 49 | 0 | 49 | 0 | 4 | 196 |
| 16 | `net/url` | 48 | 0 | 48 | 0 | 4 | 192 |
| 17 | `io` | 36 | 24 | 12 | 0 | 5 | 180 |
| 18 | `io/fs` | 53 | 22 | 31 | 0 | 3 | 159 |
| 19 | `bytes` | 33 | 8 | 25 | 0 | 4 | 132 |
| 20 | `log` | 42 | 42 | 0 | 0 | 3 | 126 |
| — | **Top20 合计** | **2165** | **791** | **899** | **475** | — | — |
| — | 其余 32 包 | 478 | 201 | 85 | 192 | — | — |
| — | **全 52 包** | **2643** | **992** | **984** | **667** | — | — |

## 3. A/B/C 判定依据（抽样证据，file:line 供抽查）

- **A 典型**：`strings.Builder` → `tools/strings.hpp:771` 的 `StringBuilder` 方法名已与 Go 一致（String/Len/Cap/Reset/Grow/Write*），`using Builder = StringBuilder` 即 +10；`encoding/json` 已有 `json::ParseJsonView`/`JsonBuilder` + `reflect::WriteJson/ReadJson`（`reflect/serializer_impl.hpp:680,693`），加 Marshal/Unmarshal 门面约 +39；`net/http` 的 `enum class Status`（`network/http.hpp:62`）和 `Headers`（`:88`）可批量导出 `Status*`/`Header`（+122）；`unicode` 283 个常量/码表 var 由 Go 源生成（+312，含 29 个函数）；`math` 21 个数值常量（28 个函数从严归 B，C++ `<cmath>` 直通即可）。
- **B 典型**：`sync/atomic` 94 个（项目内部大量 `std::atomic`（如 `metrics/metrics.hpp:262`），但无同名导出，需要新门面）；`net/http` 核心 144 个（Transport/Cookie/ServeMux/FileServer/Do 等）；`net` 180 个（Dialer/Resolver/IP/UnixConn）；`reflect` 124 个（项目 reflect 是序列化反射 `reflect/type.hpp:210 TypeInfo`，无运行期 Type/Value）；`time` 40 个（`tools/time.hpp:23` 明说不做布局串/时区，Format/Parse 是主成本）；`regexp` 49、`net/url` 48、`os` 60。
- **C 依据**：`crypto/tls` 168（Go TLS/QUIC API 与项目 OpenSSL 传输层不兼容）、`database/sql` 105（`storage/db.hpp` 是直连 SQLite，无 Driver 抽象）、`log/slog` 136、`encoding/xml` 55、`net/textproto` 40、`mime/multipart` 27、`runtime`+`runtime/debug` 86、`os/user` 16、`text/template` 34；合计 667（核心 550）。
- 零覆盖 15 包的 A/B/C：A 351（json 39 + unicode 312）、B 239（atomic 94 + url 48 + regexp 49 + os/exec 22 + json 26）、C 562；合计 1152。

## 4. 三层目标与工作量（区间 + 假设）

| 目标 | 范围 | 新增同名 | 累计全量 | 累计核心 | 人日（不含测试/文档） |
|---|---|---:|---:|---:|---:|
| 现实 1–2 周 | A1 680 + `sync/atomic` 94 | 774 | 43.7% | 41.8% | 20–30 |
| 中期 1–2 月 | + unicode 312 + B 核心子集 150 | 1236 | 57.6% | 48.9% | 60–90 |
| 80% 全 API | A+B 全做 1976 + C 类 ≥3 | 1979 | 80.0% | 78.2% | 325–670 |

- 计数只算「脚本能命中的同名声明」，**不含**语义对拍、文档、CI 时间（另加 20–30%）；2–3 人并行按 10–15 人日/周。
- A 类速率：常量/错误值/别名 30–50 个/人日；薄封装 10–20 个/人日 → 综合 0.03–0.08 人日/符号。
- B 类速率：子系统 2–5 个/人日；`sync/atomic` 类 10–15 个/人日 → 平均 0.3–0.6 人日/符号。
- 现实目标假设：只做批量声明 + 每包冒烟测试；若要求逐符号与 Go 对拍，工期 ×2–3。
- 中期目标假设：unicode 由生成器产出（3–5 人日），B 子集只做 `net/http` 常量/类型层、`os` 文件与进程基础、`time` 的 Format/Parse 主路径。
- 不含既有模块重构；新增声明建议放 `include/go2cpp/go/` 兼容层（与 `GO2CPP_WITH_GO_API` 一致），避免污染主 API。

## 5. 「80% 是否可达」论证

- **硬上限**：15 个零包 1152 符号 = 34.7% 分母；不做满 → 上限 **65.30%**。所以「只补 Top20 高频包」永远到不了 80%。
- **全做零包**：677+1152 = **55.09%**；仍需 827 个，占其余 37 包缺口（1491）的 **55.5%**——`net/http` 266、`net` 200、`reflect` 154、`os` 152、`time` 89 这些大包要补掉一半以上。
- **精准缺口**：80% = 2656；需新增 **1979**（= 现有缺口的 75%）。A+B 全做 1976 → 79.91%，**差 3 个**；从 C 类补 3 个常量即可跨过。这正说明 80% 是符号计数游戏，不等于 Go 兼容。
- **工作量**：A 992×0.03–0.08 + B 984×0.3–0.6 ≈ **325–670 人日**（1.3–2.7 人年，250 工作日/年）；3 人 6–12 个月（含测试/文档）。若 C 也做（667 个），再 +300–1000 人日。
- **结论**：**不做别名/码表灌水时，80% 全 API 不建议也不现实**；它等价于把 Go 标准库（含 TLS/QUIC、database/sql Driver、slog、runtime 内省、text/template）整体搬到 C++，与本项目「Go 风格网络/并发运行时」定位不符。

## 6. 建议的替代验收口径（可承诺、可复算）

1. **核心符号覆盖率**（func/type/method）：24.55% → 现实 41.8% → 中期 48.9% → 非 C 全做 78.2%。
2. **Top20 加权**：28.48% → 现实 59.1% → 中期 67.6% → 非 C 全做 100%（已够「Go 常用接口」叙事）。
3. **项目实际使用包清单 100%**：从 `tests/` 与示例反推真实用到的包，逐包定义「必须同名」的子集，比全 API 80% 更有意义。
4. 明确**不承诺**：全 API 80%、C 类包、以及「别名/码表刷出的数字」。

## 7. 复跑与审计

```bash
cd /UserData/CodexWorkSpace/Go2cpp
python3 scripts/go_api_coverage.py --json /tmp/go_api_cov.json   # 逐符号 JSON
python3 scripts/go_api_coverage.py --markdown                    # 矩阵表（应与本文 §1 一致）
```

- 本文数字对应 JSON 的 `summary` 与 `rows[].symbols[]`；A/B/C 由 `(pkg, kind, name, recv)` 逐符号归类后求和，A+B+C=2643。
- 复跑基线：HEAD `28941c8`、Go `go1.27.1 linux/amd64`；脚本只读扫描 `include/go2cpp/**`，未编译、未跑测试、未 commit。

## 更新（2026-11-22，170 别名后）

基线 20.39% → **28.37%**（Top20 加权 38.2%）；现实目标 43.7% 需再补约 600 个 A/B 符号；80% 结论不变（计数可达 79.91%、
工程 325–670 人日，不建议）。

## 更新（2026-11-22，atomic 后）

API 28.37%（942/3320）、核心 32.34%、Top20 38.2%；现实目标 43.7% 还需约 500 符号。
