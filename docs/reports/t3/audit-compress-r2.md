# compress 审计 R2（标准对照 8 节 + 安全 6 项）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 对照 `docs/reports/t3/module/compress.md`（158 行）与模板。判定：✅/⚠/❌。

## 8 节逐项

| 节 | 判定 | 依据 |
|---|---|---|
| 1 代码正确性 | ✅ | §1 D1-D4 均有 file:line；本轮复核 D1/D2 已修并给 commit `c7578b6`，D3/D4 仍成立。 |
| 2 默认配置 | ✅ | §2：无 CMake option、不链 `ZLIB::ZLIB`、输入 32 KiB/输出 64 KiB（`detail/constants.hpp:35,39`）。 |
| 3 扩展性 | ✅ | §3 说明 `Deflater/Inflater` 接口与 `streams` 契约；新增格式需改 2-3 处。 |
| 4 性能 | ⚠ | §4 有基准数字，但未在 `9b78edb` 复跑；无 5 轮中位 + CV。 |
| 5 API 覆盖 | ✅ | §5 矩阵逐 API→测试 file:line；本轮 ctest 3/3 通过（`go2cpp_compress_test`、`sentinel`、`cross`）。 |
| 6 安全审计 6 项 | ✅ | §6 表覆盖整数/越界/生命周期/UB/输入/错误处理。 |
| 7 用法+文档 | ✅ | §7 示例与 `docs/modules/compress.md` 核对。 |
| 8 结论 | ✅ | §8 达标/不修理由。 |

## 安全 6 项复核

| 项 | 结论 | 证据 |
|---|---|---|
| 整数溢出 | 已修 | 存储块 LEN 分块（`deflate_writer.hpp:199-236`）+ 64 位流位置（`:602`），4 GiB 回绕消除。 |
| 越界 | 无问题 | 距离三重校验（`deflate_reader.hpp:790-796`）；`MatchLength` memcpy 限界。 |
| 生命周期 | 无问题 | `Deflater/Inflater` 用 `unique_ptr<Impl>`；`errors.cpp:16-58` 静态错误单例。 |
| UB | 无问题 | 未初始化读由 `m_ok`/`m_status` 前置；`memcpy` 不重叠（窗口/输出分离）。 |
| 输入验证 | 有上限 | `kMaxHeaderString=1MiB`（`deflate_reader.hpp:242`）；动态 Huffman 表长度校验在解码器内。 |
| 错误处理 | 已改进 | 非法头/校验和/短输入均有具名错误（`errors.cpp:16-58`）。 |

## R2 结论

8 节 7 ✅ / 1 ⚠（性能未复跑）；安全 6 项 5 无问题、1 已修。无 P1。
