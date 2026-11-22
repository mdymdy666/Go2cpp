# bench suite summary

- 时间(UTC)：20261122T014633Z
- 主机/内核：DESKTOP-S3JHU55 / Linux 6.6.87.2-microsoft-standard-WSL2 x86_64
- CPU：AMD Ryzen 9 8945HX with Radeon Graphics（nproc=12）
- 绑核：CPU=10，CPU_PAIR=10,11
- 轮数：5（进程级，另有 1 轮预热不计入）
- loadavg 门禁：2.40
- 起始 loadavg：1.46 1.58 1.07 1/420 4907
- 编译器：g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0

| bench | metric | unit | n | median | CV% | p50 | p99 | valid |
|---|---|---|---:|---:|---:|---:|---:|---|
| json | go2cpp_ns_per_op | ns/op | 25 | 9861.41 | 1.32 | 9861.41 | 10115.86 | True |
| json | simdjson_ns_per_op | ns/op | 25 | 5124.59 | 1.61 | 5124.59 | 5373.92 | True |
| json | ratio_ours_over_ref | x | 1 | 1.9243 | 0.0 | 1.9243 | 1.9243 | True |
| math | sqrt_ns_per_op | ns/op | 25 | 2.4271 | 3.5 | 2.4271 | 2.6897 | True |
| math | sqrt_mops | Mops/s | 25 | 412.0143 | 3.42 | 412.0143 | 435.2178 | True |
| math | exp_ns_per_op | ns/op | 25 | 3.9137 | 2.54 | 3.9137 | 4.1982 | True |
| math | exp_mops | Mops/s | 25 | 255.5127 | 2.49 | 255.5127 | 267.8739 | True |
| math | log_ns_per_op | ns/op | 25 | 3.4735 | 1.59 | 3.4735 | 3.5211 | True |
| math | log_mops | Mops/s | 25 | 287.8941 | 1.61 | 287.8941 | 299.7153 | True |
| relay | lease_renew_ns_per_op | ns/op | 5 | 22.7 | 2.06 | 22.7 | 23.8 | True |
| relay | lease_lateness_p50_ms | ms | 5 | 6.0 | 8.75 | 6.0 | 6.0 | True |
| relay | hub_single_ns_per_iter | ns/iter | 5 | 84.8 | 0.79 | 84.8 | 85.5 | True |
| fast_channel | fast-cap0_ns_per_msg | ns/msg | 5 | 712.26 | 8.42 | 712.26 | 843.35 | True |
| fast_channel | fast-cap1024_ns_per_msg | ns/msg | 5 | 16.76 | 21.08 | 16.76 | 24.12 | True |
| fast_channel | fast-cap64_ns_per_msg | ns/msg | 5 | 10.44 | 53.51 | 10.44 | 26.87 | True |
| fast_channel | fast-try-1T_ns_per_msg | ns/msg | 5 | 4.57 | 4.92 | 4.57 | 5.12 | True |
| fast_channel | fiber-fast-cap0_ns_per_msg | ns/msg | 5 | 151.89 | 2.45 | 151.89 | 159.11 | True |
| fast_channel | fiber-fast-cap1024_ns_per_msg | ns/msg | 5 | 7.06 | 11.39 | 7.06 | 8.68 | True |
| fast_channel | fiber-fast-cap64_ns_per_msg | ns/msg | 5 | 10.73 | 8.64 | 10.73 | 12.92 | True |
| fast_channel | fiber-spsc-cap64_ns_per_msg | ns/msg | 5 | 10.19 | 9.06 | 10.19 | 10.75 | True |
| fast_channel | spsc-cap1024_ns_per_msg | ns/msg | 5 | 17.22 | 54.26 | 17.22 | 48.93 | True |
| fast_channel | spsc-cap16_ns_per_msg | ns/msg | 5 | 21.15 | 43.42 | 21.15 | 52.71 | True |
| fast_channel | spsc-cap256_ns_per_msg | ns/msg | 5 | 20.21 | 32.49 | 20.21 | 36.72 | True |
| fast_channel | spsc-cap64_ns_per_msg | ns/msg | 5 | 27.69 | 24.55 | 27.69 | 39.79 | True |
| fast_channel | spsc-try-1T_ns_per_msg | ns/msg | 5 | 1.27 | 8.52 | 1.27 | 1.52 | True |

> p99 为最近秩 `ceil(0.99*n)`；n=5 时等于最大轮，仅作上界。
> json/math 的 n=25 来自 5 进程 × 每进程 5 轮（轮内交替）。
> fast_channel 以 `reps=1` 运行，每进程 1 个样本，n=5。
