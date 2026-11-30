# tunnel 高并发 / 长时独立压测（t3 · 2026-11-22）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> **快照**：HEAD `64c1cd5`（feat/isolated；开工 10c2cc8，P0-2 于 19:07 提交）+ 工作树未提交改动
> （8 文件 +734/−127，`git diff` sha1 `8afe70`，构建于 19:11:46）。压测期间工作树持续被并行修改，
> 结论绑定该快照；前一快照 `7b868e` A/B/C 同样全过。
> **环境**：WSL2 12 核/12 GB，Release+Ninja（`.build-stress`），路径模式 `/shop/`，两端 `--token`。
> 脚本 `.dsh_tmp/tunnel_stress.py` 自起 target（GET/HEAD 200、GET 304、404）+ server + client，
> 每请求新建连接；原始采样 `E:\CodexWorkspace\Go2Cpp\.dsh_tmp\tunnel_stress_result.json`。
> **基线**：`docs/reports/t3/tunnel-audit.md`（8269276 实测 T-01/T-02/T-04）。

## 1. 结论

| 场景 | 判定 | 关键数字 |
|---|---|---|
| A 50×HEAD 保持 120s | **通过** | streams 全程 **0**（基线 50 不释放）；server fd/线程 **7/7**（基线 57/307）；50/50 200 |
| B 300/500/1000 短连接 ×3 轮 | **通过** | 1000 并发 **2999/3000=99.97%**（基线 21.4%）；300/500 均 100% |
| C 60s×50 混合 GET/HEAD/304 | **通过** | 49436 请求 **100%**；streams/fd/线程/内存不增长，结束归位 7/7 |

- **T-01 已修**：HEAD/204/205/304 在响应头写完即完成（`ResponseCompletionGuard::Finish`），不再等客户端关连接。
- **T-02 已修**：两端默认统一 `kDefaultMaxStreams=1024`；超限一律 503（不再 `Close()`+静默 RST），带 WARN/指标。
- **仍未修（如实记录）**：T-03 `Spawn()` catch 静默丢 task；T-04 每流 ~6 线程模型未变；T-08 client RSS 不归还；T-05（Windows/raw idle）本轮未覆盖（仅 Linux 路径模式）。

## 2. A：50 并发 HEAD，保持 120 s（每 10 s 采样）

| t (s) | 0 | 10 | 30 | 60 | 90 | 120 | closed+2s |
|---|---|---|---|---|---|---|---|
| streams | 0 | 0 | 0 | 0 | 0 | 0 | 0 |
| server fd/线程 | 7/7 | 7/7 | 7/7 | 7/7 | 7/7 | 7/7 | 7/7 |

- 50/50 `HTTP/1.1 200`；50/50 在响应后被关闭，EOF 中位 **0.0 s**；`streams_total=51`（50 HEAD+1 预热）；server RSS 恒 30.3 MB。
- 基线：t=10/30/60/100 s 均 closed=0/50，server 恒定 307 线程/57 fd，100 s 零释放 → **不再复现**。

## 3. B：短连接 GET，300/500/1000 并发 × 3 轮

| 并发 | 200 | 503 | 重置 | 超时 | 成功率 | 单轮耗时 | server 峰值 线程/fd/RSS | client 峰值 线程/fd/RSS |
|---|---|---|---|---|---|---|---|---|
| 300 | 900 | 0 | 0 | 0 | 100% | 0.37–0.44 s | 1205/232/147.7 MB | 1092/285/148.1 MB |
| 500 | 1500 | 0 | 0 | 0 | 100% | 0.64–0.70 s | 1963/469/236.6 MB | 1636/379/245.3 MB |
| 1000 | 2999 | 1 | 0 | 0 | **99.97%** | 1.47–1.56 s | 4633/994/518.2 MB | 4659/871/478.6 MB |

- 基线：300→128+8+164（42.7%）；500→128+61+311（25.6%）；1000→214+121+665（**21.4%**）。
- 1000 并发唯一的 1×503 出现在首轮，与新增 `max_connections=1000` 边界一致（1000 公网+1 控制=1001）。
- 峰值线程/内存与基线（4705 线程/497 MB）同量级 → **T-04 未改善**，1 万并发仍不可行。
- 结束后：streams=0、server 7/7、client 5/5；client RSS 停在 135.5 MB（T-08）。

## 4. C：60 s、50 并发混合（GET 200 / HEAD 200 / GET 304 各 1/3）

| 指标 | 实测 |
|---|---|
| 总请求 / 成功率 | **49436 / 100%**（200×32959、304×16477；0×503、0 重置、0 超时，≈824 req/s）|
| streams（5 s 采样） | 19–45 波动，无单调增长；`streams_total=49437` |
| fd/线程/RSS 峰值 | server 60/307/86.3 MB；client 57/305/81.2 MB |
| 结束 +2 s | streams=0；server 7/7/76.4 MB；client 5/5/73.5 MB |

- 304（`StatusHasNoBody`）与 HEAD 同样即时完成；60 s 内 49437 条流全部回收，无 503/重置。

## 5. 已复现 / 未复现

- **已复现（旧树）→ 新树不再出现**：T-01（HEAD 流 100 s 0 释放、307 线程/57 fd）、T-02（1000 并发仅 21.4%、
  静默 RST）、「探针 4.3 h 耗尽 256 流」的前置条件。
- **未出现**：A 保持 120 s、C 60 s 后 streams 均归 0；全程无超时；B 的 503 仅 1 次且为连接上限边界。
- **仍存在**：T-03/T-04/T-08（见 §1）。另：压测期间工作树被并行修改（client 修复 19:07 提交为 64c1cd5，
  server 侧又混入安全 P0 改动：token 必填、`max_connections`/`max_registrations`），压测结束时工作树已再变为
  `8b2fcfc`；最终候选收敛后需复跑。

## 6. 复跑

```bash
cd /UserData/CodexWorkSpace/Go2cpp        # 不是 E:\CodexWorkspace\Go2Cpp（旧副本）
cmake -S . -B .build-stress -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C .build-stress tunnel-server tunnel-client
python3 .dsh_tmp/tunnel_stress.py --scenario all     # 结果 JSON 同目录
```

- 局限：单机回环、无 TLS、未测 Windows 客户端/子域名/raw 模式；RSS 仅观察 ≤120 s，未测 24 h 斜率。
