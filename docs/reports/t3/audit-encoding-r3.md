# encoding D 阶段审查 r3（对抗性验证）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 基线：`9b78edb`。目标：证伪 r1/r2 的乐观结论、复核「已修」声称、找未覆盖分支。**未跑新探针**（试编 `Base64Encoding::StdEncoding` 失败，API 名不符，未再试；如实记录）。

## 挑战与结论

| # | 挑战 | 检验 | 结果 |
|---|---|---|---|
| A1 | r2 说 D1 已修，会不会只是部分修？ | `grep -n m_comma src/encoding/csv.cpp` → `:251/:283/:303` 三处读路径 + `:343/:350` setter；唯一 `','` 在 `:337`（writer 默认构造） | **确认已修**，r2 成立 |
| A2 | D1 修复是否覆盖引号字段内分隔符？ | `csv.cpp:251` 位于引号字段闭合后的 `after == m_comma` 分支；`:283` 非引号主循环；`:303` 记录间分隔 | **覆盖三种路径**，无遗漏分支 |
| A3 | E-2 孤立 `\r` 是否只是注释错、实际已剥？ | `csv.cpp:296-305`：非引号循环对 `\r` 仅当 `m_pos+1<size && data[m_pos+1]=='\n'` 才 break，否则 `field.push_back(c)` | **确实保留 `\r`**，P2 成立 |
| A4 | E-3 是否被「长度非 4 倍数」前置分支掩盖？ | `"Zg==Zm9v"` len=8，`len%4==0` 不进前置分支；进入 `i+4<len` 首轮即 `v2='='` | **P2 成立**；错误码仍拒绝 |
| A5 | D5/E-6 `EncodedLen` 溢出能否触发？ | 需 `n > SIZE_MAX/3`，而 `std::string_view` 上限受地址空间约束；32 位下需单串 >1.4 GB | **实际不可达**，维持 P3 |
| A6 | E-5 `noexcept` 是否真会 terminate？ | `ShortBuffer()`：`std::string` 拼接 + `Tagged()` → `make_shared`（`binary.cpp:136-155`），调用链确在 `noexcept` 内 | **成立但仅 OOM**，P3 |

## 未覆盖分支（如实）

- `base64.cpp:360-381` 之后未逐行读：raw 编码 `len%4==2/3` 的尾 quantum、`DecodeString` 便捷层未验证。
- `csv.cpp` 引号字段内 `""` 转义、`SetTrimLeadingSpace`、`SetComment` 的组合路径未逐条推演。
- 未跑 ASan/UBSan；未做 Go 对照（本机无 Go 运行时调用）。

## 复核「已修」声称

- D1 属**真修复**（三处读取统一 `m_comma`），非注释式修复；r1/r2 的 P1=0 判定成立。
- 报告 `module/encoding.md:28` 仍称 P1 未修 → **报告滞后于代码**，不影响收敛判定。

## 结论

**P1=0（三轮）→ 按 D-2 收敛**；P2=E-2/E-3（未修），P3=E-4~E-7。剩余风险集中在「报告状态未同步」与「无动态反例」。
