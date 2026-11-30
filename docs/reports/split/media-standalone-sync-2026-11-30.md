# media-standalone 九阶段同步报告（2026-11-30）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

## 结论
主仓 media 九阶段 ④（`be426dc`）与 jitter 同功能参考（`a87b99a`/`4c14c56`）已同步：
`SrtpSession::ProtectBatch` + D1 `roc==0` clamp（`srtp.cpp:766`）+ 测试
`TestProtectBatch`/`TestReferenceParity`。ctest **4/4**、**32,893 checks / 0**、3 示例 rc=0。

## 同步内容（命名空间 `g2cmedia`）
| 文件 | 变更 | 说明 |
|---|---|---|
| `include/media/srtp.hpp` | +23 | `ProtectBatch` 声明（一批一次 key schedule） |
| `src/media/srtp.cpp` | +2 / +74 | `EstimateIndex` clamp；`ProtectBatch` 先校验后写，失败不改 out |
| `tests/test_srtp.cpp` | +88 | 16 包逐字节对拍、坏 seq 整批失败、roc==0 回归 |
| `bench/media/jitter_ref.hpp` | 新增 436 | 同功能参考（map 重排窗口 + RFC 3550 抖动），只供测试对拍，不进库 |
| `tests/test_jitter_buffer.cpp` | 1,539→1,831 | `TestReferenceParity` 10 场景逐包对拍（含 32 位回绕） |

`media.md §10.5–10.7` 结论落地：SRTP **293/0**；变异（还原 `v = roc_ - 1U`）1 failure → 还原 293/0；
jitter 同功能比值 **0.513×/0.213×**（达标；旧 1.793× 是非同功能口径）；OpenSSL 对照 **0.745×/0.706×**；
D1 修复只影响「roc==0 + 超前包」，正常回绕路径不变。

## 验证（干净 build，GCC 13.3.0，Release）
```bash
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j8 && ctest --test-dir build --output-on-failure
```
- build rc=0（0 error）；ctest **4/4 passed**（18.89 s）
- checks：srtp **293**（新增 43）、jitter **17,646**（新增 170）、dtls 10,217、video 4,737；
  合计 **32,893 / 0**
- 示例 `srtp_protect` / `dtls_srtp_keys` / `video_codec_10frames` **3/3 rc=0**

## 未做 / 风险 / 下一步
- 未做：`bench_srtp_batch.cpp` / `bench_jitter_ref.cpp` 未移植（standalone 无 bench 目标；主仓数字：
  批量 718.66 ns vs 逐包 742.55 ns = **0.968x**；jitter 0.513×/0.213×）。
- 未做：Windows/MSVC 未实测。
- 风险：纯新增 API，旧 `Protect`/`Unprotect` 行为不变；回滚 = 还原 3 个文件并删除 `bench/`。
- 下一步：若需基准，新增 `MEDIA_BUILD_BENCH` 目标并搬运两个 bench 文件。
