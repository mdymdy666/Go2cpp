# Windows 绑核复跑 summary

- 时间(UTC)：20261122T014847Z
- 主机：DESKTOP-S3JHU55 / Windows-11-10.0.26200-SP0
- 逻辑 CPU：32，物理核：16
- 单线程绑核：[30]；fast_channel 绑核：[30, 31]；CPU 利用率门禁：25.0%
- 进程轮数：5

| platform | metric | n | median | CV% | p50 | p99 |
|---|---|---:|---:|---:|---:|---:|
| mingw | bench_exp_mops | 5 | 211.57 | 0.11 | 211.57 | 211.92 |
| mingw | bench_log_mops | 5 | 217.41 | 0.11 | 217.41 | 217.9 |
| mingw | bench_sqrt_mops | 5 | 400.11 | 0.08 | 400.11 | 400.5 |
| mingw | exp_mops | 25 | 215.394 | 0.39 | 215.394 | 216.742 |
| mingw | fast-cap0_ns_per_msg | 5 | 1584.94 | 0.72 | 1584.94 | 1594.65 |
| mingw | fast-cap1024_ns_per_msg | 5 | 5.54 | 2.78 | 5.54 | 5.7 |
| mingw | fast-cap64_ns_per_msg | 5 | 5.22 | 8.79 | 5.22 | 6.4 |
| mingw | fast-try-1T_ns_per_msg | 5 | 4.65 | 0.46 | 4.65 | 4.7 |
| mingw | fiber-fast-cap0_ns_per_msg | 5 | 802.82 | 1.23 | 802.82 | 823.99 |
| mingw | fiber-fast-cap1024_ns_per_msg | 5 | 9.04 | 3.25 | 9.04 | 9.63 |
| mingw | fiber-fast-cap64_ns_per_msg | 5 | 31.73 | 3.0 | 31.73 | 33.52 |
| mingw | fiber-spsc-cap64_ns_per_msg | 5 | 29.71 | 2.83 | 29.71 | 31.0 |
| mingw | hub_single_ns_per_iter | 5 | 177.3 | 0.3 | 177.3 | 178.2 |
| mingw | lease_lateness_p50_ms | 5 | 20.0 | 13.54 | 20.0 | 23.0 |
| mingw | lease_renew_ns_per_op | 5 | 32.9 | 0.49 | 32.9 | 33.2 |
| mingw | log_mops | 25 | 221.25 | 0.45 | 221.25 | 221.887 |
| mingw | spsc-cap1024_ns_per_msg | 5 | 10.72 | 0.74 | 10.72 | 10.83 |
| mingw | spsc-cap16_ns_per_msg | 5 | 11.63 | 1.47 | 11.63 | 11.69 |
| mingw | spsc-cap256_ns_per_msg | 5 | 10.88 | 1.43 | 10.88 | 11.21 |
| mingw | spsc-cap64_ns_per_msg | 5 | 10.75 | 0.6 | 10.75 | 10.8 |
| mingw | spsc-try-1T_ns_per_msg | 5 | 1.53 | 0.76 | 1.53 | 1.55 |
| mingw | sqrt_mops | 25 | 539.377 | 0.31 | 539.377 | 542.376 |
| msvc | bench_exp_mops | 5 | 303.77 | 0.61 | 303.77 | 306.09 |
| msvc | bench_log_mops | 5 | 283.22 | 3.5 | 283.22 | 286.58 |
| msvc | bench_sqrt_mops | 5 | 401.66 | 0.23 | 401.66 | 402.65 |
| msvc | fast-cap0_ns_per_msg | 5 | 589.31 | 1.28 | 589.31 | 606.68 |
| msvc | fast-cap1024_ns_per_msg | 5 | 4.67 | 4.53 | 4.67 | 5.04 |
| msvc | fast-cap64_ns_per_msg | 5 | 12.97 | 25.06 | 12.97 | 13.83 |
| msvc | fast-try-1T_ns_per_msg | 5 | 4.65 | 1.6 | 4.65 | 4.84 |
| msvc | fiber-fast-cap0_ns_per_msg | 5 | 283.78 | 0.7 | 283.78 | 286.93 |
| msvc | fiber-fast-cap1024_ns_per_msg | 5 | 7.62 | 2.83 | 7.62 | 8.05 |
| msvc | fiber-fast-cap64_ns_per_msg | 5 | 15.04 | 2.85 | 15.04 | 15.57 |
| msvc | fiber-spsc-cap64_ns_per_msg | 5 | 15.49 | 25.35 | 15.49 | 27.02 |
| msvc | hub_single_ns_per_iter | 5 | 202.6 | 0.91 | 202.6 | 205.4 |
| msvc | lease_lateness_p50_ms | 5 | 14.0 | 27.48 | 14.0 | 18.0 |
| msvc | lease_renew_ns_per_op | 5 | 24.5 | 0.48 | 24.5 | 24.6 |
| msvc | spsc-cap1024_ns_per_msg | 5 | 12.95 | 2.61 | 12.95 | 13.31 |
| msvc | spsc-cap16_ns_per_msg | 5 | 14.67 | 11.62 | 14.67 | 18.52 |
| msvc | spsc-cap256_ns_per_msg | 5 | 13.55 | 1.95 | 13.55 | 13.88 |
| msvc | spsc-cap64_ns_per_msg | 5 | 13.53 | 6.3 | 13.53 | 15.41 |
| msvc | spsc-try-1T_ns_per_msg | 5 | 2.84 | 5.06 | 2.84 | 2.85 |

> math_test / relay 每进程 1 个样本；fast_channel 以 reps=1 运行，每进程 1 个样本。
> p99 为最近秩 ceil(0.99*n)，n=5 时等于最大轮，仅作上界。
