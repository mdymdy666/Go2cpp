# json × nlohmann/RapidJSON 10 万随机对拍（S3a-5）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树 `/UserData/CodexWorkSpace/Go2cpp` @ `feat/isolated` `540b1e0`（2026-11-28）
- 工具：`tests/json/test_cross_check.cpp`（300 行，种子 20261128）；独立构建 `.build-s3a5`
- 三方：go2cpp 自研 DOM；nlohmann_json 3.11.3（`/usr/include/nlohmann`）；RapidJSON（`/usr/include/rapidjson`）
- 口径：RapidJSON 启用 `kParseFullPrecisionFlag`（默认模式有 1 ulp 误差，见 §3）

## 1. 方法
每篇文档同时喂给三方；两库的 parse 结果各自 `dump()` 后交 go2cpp 回读，再用 go2cpp
`Write` 重写为规范文本，与原文的规范文本逐字节比较。Writer 的「最短往返浮点 +
`.0` 类型保持 + 对象插入序」使字节相等 ⇒ 数值 bit 级、字符串字节级、类型与结构语义
一致，等价于 DOM 逐字段比对；对象 key 生成为 `k0000…` 升序，保证 nlohmann 的
`std::map` 排序不会引入伪差异。另对三份 dump 做三方互读（每 10 篇抽 1 篇）。

## 2. 10 万对拍结果
| 指标 | 数值 |
|---|---|
| 文档数 / 三方均解析成功 | 100000 / 100000 |
| 规范文本比较次数 | 230000（10 万 ×2 库 + 3 万 dump ×3） |
| **差异数** | **0（一致率 100%）** |
| dump 互读 | 30000 份 dump / 260000 次回读，全部成功 |
| 耗时 | 392 ms（Release，WSL2，未绑核） |
| 覆盖 | null/bool/int64 极值/double 极值（±0、DBL_MAX、denorm_min、1e308）/转义/UTF-8/控制字符/代理对/1–64 KiB 大字符串（100 篇）/array/object/空容器/嵌套 1–10 层 |

## 3. 差异分类
随机语料 `真差异=0 浮点格式=0 表示差异=0 键顺序=0 重复键=0 其它=0`。分类器按
「数字 token 全替换为 `#` 后的骨架」判定：骨架相同 → 浮点/数值格式，否则真差异。

- **RapidJSON 默认精度（已隔离的外部差异）**：同一 300 篇语料用默认 flags 时出现
  29 条差异，全部为末位 1 ulp（如 `-4.6687957342677448e-212` 被解析成相邻 double），
  改用 `kParseFullPrecisionFlag` 后归零。对拍采用 full precision 口径，避免误判 go2cpp。
- **超 int64 整数（设计选择）**：`123456789012345678901234567890` → go2cpp `Decimal`
  原样保留，两库为 `double`（1.2345678901234568e+29）。随机语料 int 限定 int64 内。
- **重复键（设计选择）**：`{"b":1,"a":2,"b":3}` → go2cpp 保留 3 成员、`Find("b")=1`
  （默认 `duplicate_key=kFirst`）；RapidJSON 同样 3 成员、首个=1；nlohmann 去重留最后
  （size=2，b=3）。三方不一致属语义选择，未计入失败。
- **键顺序**：go2cpp/RapidJSON 保持插入序，nlohmann 按 `std::map` 排序；随机语料 key
  升序规避，固定探针 `{"b":1,"a":2}` 佐证。

## 4. 非法输入行为矩阵（1=接受，0=报错；不要求错误码一致）
| 输入 | go2cpp | nlohmann | rapidjson | 说明 |
|---|---|---|---|---|
| 截断对象/数组、坏转义、尾随垃圾、空串、NaN、Infinity、裸 `-`、裸控制字符 | 0 | 0 | 0 | 9 类全部一致报错 |
| `[1e999]` | **1** | 0 | 0 | go2cpp 以 Decimal 保任意精度（设计），两库报 out_of_range/NumberTooBig |
| UTF-8 BOM + `{}` | **0** | 1 | 1 | go2cpp 拒绝 BOM，两库默认跳过（宽容度差异） |

## 5. 变异记录
- 改坏：`src/json/parser.cpp:415` 的 `value /= kPow10[-total_exponent]` → `*=`（数字指数分支）。
- 红：重编后 10 万对拍 `diffs=19`（全为浮点格式），进程退出 1。
- 绿：还原后 `MUTATION` 计数 0、`git diff src/json` 为空，10 万对拍 `diffs=0`，退出 0。

## 6. 验证与结论

- `ctest --test-dir .build-s3a5 -R json --output-on-failure` → **23/23 passed，1.52 s**（含本用例）。
- 结论：10 万随机文档 + 3 万 dump 互读，go2cpp 与两库语义 100% 一致；未发现 go2cpp
  真差异。已知差异均为第三方开关/设计选择（§3、§4），已逐条列明。
- 未做：序列化互读为 1/10 抽样（非全量 10 万）；错误码/offset 不比对（任务不要求）；
  超 int64 随机整数未入主语料（固定探针分类）。
- 风险：分类器为启发式（数字骨架），多类差异混合时可能归入「真差异」；RapidJSON
  默认精度差异需在其它对拍中同样显式开 full precision。
