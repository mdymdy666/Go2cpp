# Windows 绑核复跑 summary

- 时间(UTC)：20261122T015138Z
- 主机：DESKTOP-S3JHU55 / Windows-11-10.0.26200-SP0
- 逻辑 CPU：32，物理核：16
- 单线程绑核：[30]；fast_channel 绑核：[30, 31]；CPU 利用率门禁：25.0%
- 进程轮数：5

| platform | metric | n | median | CV% | p50 | p99 |
|---|---|---:|---:|---:|---:|---:|
| mingw | bench_exp_mops | 5 | 211.2 | 0.8 | 211.2 | 212.02 |
| mingw | bench_log_mops | 5 | 216.67 | 0.31 | 216.67 | 217.02 |
| mingw | bench_sqrt_mops | 5 | 400.18 | 0.65 | 400.18 | 400.9 |
| mingw | exp_mops | 25 | 213.547 | 3.69 | 213.547 | 215.404 |
| mingw | log_mops | 25 | 220.46 | 0.96 | 220.46 | 221.854 |
| mingw | sqrt_mops | 25 | 539.081 | 0.82 | 539.081 | 541.169 |
| msvc | bench_exp_mops | 5 | 303.26 | 1.63 | 303.26 | 305.2 |
| msvc | bench_log_mops | 5 | 274.92 | 1.54 | 274.92 | 284.03 |
| msvc | bench_sqrt_mops | 5 | 395.91 | 1.7 | 395.91 | 401.05 |
| msvc | exp_mops | 25 | 313.54 | 4.65 | 313.54 | 357.696 |
| msvc | log_mops | 25 | 276.693 | 4.66 | 276.693 | 302.064 |
| msvc | sqrt_mops | 25 | 539.098 | 0.61 | 539.098 | 546.798 |

> math_test / relay 每进程 1 个样本；fast_channel 以 reps=1 运行，每进程 1 个样本。
> p99 为最近秩 ceil(0.99*n)，n=5 时等于最大轮，仅作上界。
