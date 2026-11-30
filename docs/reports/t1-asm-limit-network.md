# T1.3 性能热点（3）：HTTP/1.1 静态文件 + 解析器复跑（2026-11-17）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 目标：验证 `docs/reports/a3-network-bench.md`（2026-11-14，HEAD 22601a1）的「N1 静态文件
> 1.114×（慢 11.4%，未达标）」在当前 HEAD（含 P2 全部修复）下是否变化。
> 基准：`.build-a3/a3_network_bench`（`cmake -B .build-a3 -DCMAKE_BUILD_TYPE=Release
> -DGO2CPP_BUILD_TESTS=ON -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_MEDIA=ON`）。
> 命令：报告 §2（服务端 `taskset -c 2`、nginx 同核、客户端 `taskset -c 4`、5 轮 × 8000 请求交替）。
> 平台：WSL2 Linux，AMD Ryzen 9 8945HX，nginx 1.24.0（单进程，同核）。

## 1. 本轮结果（5 轮 × 8000 请求，1024 B 静态文件）

| 实现 | median rps | CV | min / max | bytes/req |
|---|---:|---:|---|---:|
| go2cpp | **9,230.62** | **0.689%** | 9,168.74 / 9,330.16 | 1,228 |
| nginx | 8,667.63 | 3.585% | 8,435.12 / 9,153.81 | 1,272 |
| **比值（go2cpp/nginx）** | **1.0650** | — | — | 0.966 |

解析/序列化（5 轮 × 400,000）：

| 项 | median | CV |
|---|---:|---:|
| request_parse | 306.82 ns/请求 | 1.923% |
| response_serialize | 112.00 ns/消息（1,121 B） | 3.297% |

## 2. 与历史对照

| 指标 | 2026-11-14（22601a1） | 2026-11-17（本复跑） | 变化 |
|---|---:|---:|---|
| N1 静态文件比值 | **1.114×**（go2cpp 慢 11.4%，未达标） | **1.065×**（go2cpp 快 6.5%） | **改善 4.9 个百分点，已达标** |
| 解析 ns/请求 | 276 ns | 306.82 ns | 慢 11.2%（见 §3 归因） |
| nginx CV | 1.237% | 3.585% | 本轮负载更高 |

## 3. 解读与诚实标注

1. **N1 改善原因未归因**：2026-11-14 之后到本轮之间 network 模块没有直接改动（P2 修复集中在
   p2p/rpc/tunnel/distributed/debug/bento 等），可能是 WSL2 环境/负载差异 + 静态文件路径的
   缓存状态差异；**不能宣称「代码优化带来的改善」**——如实标注为「同窗口复跑结果，原因待归因」；
2. 本轮 nginx 侧 CV 3.585%（仍 <5% 阈值，但高于历史 1.237%），说明机器负载波动更大，
   绝对值仅供同窗口对比；
3. 解析 306.82 ns vs 历史 276 ns 慢 11.2%：编译器同为 g++ 13.3.0、参数相同——可能负载导致；
   下一轮可在低负载窗口复跑一次确认；
4. **RSS**：客户端 `vmhwm 5,228 KB`（与历史一致量级）；
5. 结论：**N1 在本轮复跑中达标（1.065× ≤ 1.10×）**，但因原因未归因，A3 网络报告状态改为
   「复跑达标（待低负载复核）」，不宣称已修复。

## 4. 复跑命令（可复现）

```bash
cmake -B .build-a3 -G Ninja -DCMAKE_BUILD_TYPE=Release -DGO2CPP_BUILD_TESTS=ON \
  -DGO2CPP_WITH_APP=ON -DGO2CPP_WITH_MEDIA=ON -DGO2CPP_WITH_TLS=OFF
ninja -C .build-a3 a3_network_bench -j8
# 准备 /tmp/a3/www/f1k.bin 与 nginx.conf（见 a3-network-bench.md §2），然后：
taskset -c 2 ./.build-a3/a3_network_bench --serve 28081 /tmp/a3/www &
taskset -c 2 /usr/sbin/nginx -c /tmp/a3/nginx.conf &
taskset -c 4 ./.build-a3/a3_network_bench --client 28081 28082 --rounds 5 --reqs 8000 --path /f1k.bin
taskset -c 3 ./.build-a3/a3_network_bench --parse 400000
```
