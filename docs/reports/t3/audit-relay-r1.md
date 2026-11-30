# relay 审计 R1（缺陷猎手）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- HEAD `d26f29c`；范围 `src/relay`（hub 63、lease 697、relay_pipe 1023、splice_pipe 574）、`include/go2cpp/relay`（4 hpp，约 1.4k 行）。
- 已知 C7：`Hub::CloseKey` 的「Lookup 保证为空」不成立；台账判定为文档不一致并已修（`ea6616e`）。

## 缺陷/复核

| ID | P | file:line | 现状 | 判定 |
|---|---|---|---|---|
| C7（复核） | — | `include/go2cpp/relay/hub.hpp:386-401` | 契约明写「只有在无并发 Register 时，返回时该 key 才不可见、Lookup 为空；Close() 回调内 Register 会复活，是允许的重入语义」 | **真修（文档+契约）** |
| C7-test | — | `tests/relay/test_hub.cpp:202-240` | 用例 `test_close_key_lookup_empty_requires_no_concurrent_register` 固化复活语义，并做 100 轮 CloseKey vs Register 竞争 | **真修（测试覆盖）** |
| L1 | P3 | `tests/relay/test_hub.cpp:235-238` | 并发变体的「返回值与关闭前是否存在一致」只在单线程查询下断言（测试注释自认）；CloseKey 返回值在并发 Register 下无强语义 | 调用方不能依赖返回值判「是否清空」 |

## 已确认正确（读到的部分）

- `Unregister` 幂等、空 conn 为空操作、移除最后一条后 key 自动删除（hub.hpp:366-378 注释）。
- `CloseKey` 实现顺序「锁内摘表 → 锁外 Close」（hub.hpp:390-397 注释），Close() 内可安全回调 Hub。
- `Keys()` 持全部分片锁复制，快照一致（hub.hpp:404-409）。

## 未覆盖

- `hub.cpp` 63 行未读；`relay_pipe.cpp` 1023、`splice_pipe.cpp` 574、`lease.cpp` 697 未读；
- 未跑 relay 测试（报告称 7/7 通过，见 two-platform-subset:17）。

## R1 结论

0 P0/P1；C7 **真修**（契约 + 测试双证据）；新增 L1（P3，返回值弱语义）。
