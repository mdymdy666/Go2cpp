# bench suite summary

- 时间(UTC)：20261122T092021Z
- 主机/内核：DESKTOP-S3JHU55 / Linux 6.6.87.2-microsoft-standard-WSL2 x86_64
- CPU：AMD Ryzen 9 8945HX with Radeon Graphics（nproc=12）
- 绑核：CPU=10，CPU_PAIR=10,11
- 轮数：15（进程级，另有 1 轮预热不计入）
- loadavg 门禁：1.5
- 起始 loadavg：2.79 1.19 1.49 1/476 1812
- 编译器：g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0

| bench | metric | unit | n | median | CV% | p50 | p99 | valid |
|---|---|---|---:|---:|---:|---:|---:|---|
| relay | lease_renew_ns_per_op | ns/op | 15 | 22.8 | 3.6 | 22.8 | 25.0 | True |
| relay | lease_lateness_p50_ms | ms | 15 | 5.0 | 8.15 | 5.0 | 6.0 | True |
| relay | hub_single_ns_per_iter | ns/iter | 15 | 77.8 | 4.09 | 77.8 | 86.8 | True |
| fast_channel | fast-cap0_ns_per_msg | ns/msg | 15 | 167.69 | 20.37 | 167.69 | 237.39 | True |
| fast_channel | fast-cap1024_ns_per_msg | ns/msg | 15 | 17.27 | 10.57 | 17.27 | 21.55 | True |
| fast_channel | fast-cap64_ns_per_msg | ns/msg | 15 | 10.3 | 134.78 | 10.3 | 120.69 | True |
| fast_channel | fast-try-1T_ns_per_msg | ns/msg | 15 | 4.61 | 1.95 | 4.61 | 4.68 | True |
| fast_channel | fiber-fast-cap0_ns_per_msg | ns/msg | 15 | 144.92 | 3.11 | 144.92 | 155.33 | True |
| fast_channel | fiber-fast-cap1024_ns_per_msg | ns/msg | 15 | 7.05 | 35.83 | 7.05 | 19.05 | True |
| fast_channel | fiber-fast-cap64_ns_per_msg | ns/msg | 15 | 10.82 | 10.12 | 10.82 | 13.6 | True |
| fast_channel | fiber-spsc-cap64_ns_per_msg | ns/msg | 15 | 9.0 | 10.12 | 9.0 | 11.17 | True |
| fast_channel | spsc-cap1024_ns_per_msg | ns/msg | 15 | 18.39 | 26.33 | 18.39 | 38.34 | True |
| fast_channel | spsc-cap16_ns_per_msg | ns/msg | 15 | 23.23 | 39.27 | 23.23 | 54.29 | True |
| fast_channel | spsc-cap256_ns_per_msg | ns/msg | 15 | 18.83 | 26.59 | 18.83 | 35.69 | True |
| fast_channel | spsc-cap64_ns_per_msg | ns/msg | 15 | 19.37 | 31.76 | 19.37 | 39.78 | True |
| fast_channel | spsc-try-1T_ns_per_msg | ns/msg | 15 | 1.25 | 3.46 | 1.25 | 1.29 | True |

> p99 为最近秩 `ceil(0.99*n)`；n=5 时等于最大轮，仅作上界。
> json/math 的 n=25 来自 5 进程 × 每进程 5 轮（轮内交替）。
> fast_channel 以 `reps=1` 运行，每进程 1 个样本，n=5。
