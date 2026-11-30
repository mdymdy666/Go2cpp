# standalone 命名空间改为 g2c 前缀（2026-11-28）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）
- 决策：用户 2026-11-28 决定 `json / hash / error / frame / net` 五个 standalone 项目统一使用 `g2c<模块>` 顶层前缀，
  消除多库共存时 `go2cpp::error` / legacy `go2cpp` 等符号的 multiple definition（实证见 [symbol-conflict-2026-11-28.md](symbol-conflict-2026-11-28.md)）。
- 环境：WSL2 / GCC 13.3.0 / CMake / Release；每项目独立 `rm -rf build` 后重建。
- 结论：5 项目改名完成；5 库 `-Wl,--whole-archive` 链接 **rc=0**；5 库组合调用测试 **rc=0**。

## 1. 命名映射

| 项目 | 原命名空间 | 新命名空间 |
|---|---|---|
| json | `go2cpp::json`（+ `::core` / `::detail`） | `g2cjson`、`g2cjson::core`、`g2cjson::detail` |
| hash | `go2cpp::hash` | `g2chash` |
| error | `go2cpp::error`；legacy `go2cpp` | `g2cerror::error`；legacy 顶层 `g2cerror`（`Wrap`/`NewError`/`Unwrap`/`JoinError`） |
| frame | `go2cpp::frame`；内嵌 `go2cpp::error` | `g2cframe`；`g2cframe::error`、`g2cframe::detail` |
| net | 根 `go2cpp`；`go2cpp::net` 及 15 个组件 | `g2cnet`；`g2cnet::net`、`g2cnet::concurrency`、`g2cnet::platform`、`g2cnet::debug`、`g2cnet::log`、`g2cnet::io`、`g2cnet::sync`、`g2cnet::core`、`g2cnet::hash`、`g2cnet::config`、`g2cnet::detail` 等 |

实现要点：

- error 的 legacy 层与类型链层各有一套同名 `Error`/`ErrorPtr`，**必须**分处 `g2cerror` 与 `g2cerror::error`，不能合并。
- frame 内嵌错误体系独立为 `g2cframe::error`，与 `g2cerror::error` 隔离；net 网络核心保留 `g2cnet::net` 以维持 `using net::Address` 一类兼容别名，15 个组件统一 `g2cnet::*`，汇编符号同步为 `g2cnet_context_*`。
- 注释与字符串一并替换；`go2cpp/...` include 历史路径保留（不属于命名空间）。

## 2. 逐项目验证（clean build）

| 项目 | 改动文件 | 替换处 | 构建 | ctest | examples |
|---|---|---|---|---|---|
| json | 40 | 231 | 0 error / 0 warning | **5/5 passed** | 3/3 rc=0 |
| hash | 26 | 150 | 0 error / 0 warning | **1/1 passed** | 3/3 rc=0 |
| error | 13 | 236 | 0 error / 0 warning | **2/2 passed** | 3/3 rc=0 |
| frame | 15 | 170 | 0 error / 1 warning | **4/4 passed** | 3/3 rc=0 |
| net | 75 + 1 `.S` | 512 | 0 error / 4 warning | **5/5 passed** | 3/3 rc=0 |

warning 均为历史既有、与改名无关：frame 为 GCC 13 `-Wnonnull` 第三方头误报；net 为 `src/net/winsock_init.hpp` 的 `-Wcomment`。
5 个项目 `grep -rn 'go2cpp::' include src tests` = **0**。

## 3. 跨项目验收（关键）

```bash
cd /tmp && printf 'int main(){return 0;}\n' > combo.cpp
W=/UserData/CodexWorkSpace
g++ -std=c++17 combo.cpp -o combo -Wl,--whole-archive \
  $W/json-standalone/build/libjson.a $W/hash-standalone/build/libhash.a \
  $W/error-standalone/build/liberror.a $W/frame-standalone/build/libframe.a \
  $W/net-standalone/build/libnet.a -Wl,--no-whole-archive   # 实测 rc=0（未加 -pthread 也为 0）
```

组合测试：同一 TU include 五库并调用 `g2cjson::ParseJsonView`、`g2chash::Sha256::Digest`、
`g2cerror::NewError` + `g2cerror::error::NewError`、`g2cframe::FrameCodec::Encode`、
`g2cnet::net::ByteArray`，同命令链接（加 `-pthread`）编译 rc=0，运行输出
`combo failures=0 wire=18 sha0=ba legacy=legacy`、rc=0；`nm -C lib{json,hash,error,frame,net}.a | grep -c 'go2cpp::'` 全部为 **0**。

## 4. 变异
不适用（纯命名空间重命名，无逻辑分支）。替代证据：改名前的 multiple definition 报告 + 改名后
whole-archive `rc=0` + `nm` 无 `go2cpp::` 符号 + 5 库组合运行 `rc=0`。

## 5. 未做 / 风险 / 下一步

- **未做**：`concurrency-standalone` 未触碰（另一 agent 创建中，命名空间暂为 `go2cpp::concurrency`），待其完成后由父 agent 统一改 `g2cconcurrency` 并复验 6 库链接。
- **风险**：各库顶层前缀唯一，`detail`/`core` 等通用子命名空间不跨库冲突；但若后续再从主仓复制模块，需同步改前缀，否则会把 `go2cpp::` 符号带回来。
- **下一步**：`g2cconcurrency` 完成后重跑「6 库 whole-archive + 6 库组合测试」。

## 追加：concurrency-standalone（`g2cconcurrency`）与 6 库验收（2026-11-28 12:15）

- **concurrency-standalone**：53 头 + 16 源 + 14 tests + 3 examples；命名空间 **`g2cconcurrency`**（子层 debug/sync/core/context/error/platform/detail）；
  `ctest 14/14`（84.61 s）；`nm libconcurrency.a | grep -c 'go2cpp::'` = **0**。
- **6 库 whole-archive 链接**：
  ```bash
  g++ -std=c++17 combo6.cpp -o combo6 -Wl,--whole-archive \
    json/libjson.a hash/libhash.a error/liberror.a frame/libframe.a net/libnet.a concurrency/libconcurrency.a \
    -Wl,--no-whole-archive -pthread
  ```
  → **rc=0**（combo6 2.0 MB，无 multiple definition）。
- **结论**：6 个 standalone 项目（json/hash/error/frame/net/concurrency）命名空间全部唯一化，**可同时链接**；此前的 `go2cpp::error/legacy` 多定义问题彻底消失。
