# net 模块差距矩阵（阶段②，@ cd1dbb3）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp` @ `cd1dbb3`（feat/isolated）；实测 WSL2 6.6.87、12 vCPU。
- 现状文件：`src/network/http.cpp`（2104 行）、`include/go2cpp/network/http.hpp`（786 行）、
  `src/network/socket.cpp`（2295 行）、`tests/bench/a3_network_bench.cpp`（455 行）。
- 基线数字（模块已有记录，本轮复测）：N1 静态 `go2cpp/nginx = 1.1136×`（未达 ≤1.1×）、
  L1-sim `4936 Ir/请求`、`a3_network_bench` CV 3.443%/1.307%。

| # | 机制（来源） | 现状 file:line | 差距 | 最小实现 | 工作量 | 本轮 |
|---|---|---|---|---|---|---|
| N1 | 静态路径吞吐 ≤1.1× nginx（nginx `ngx_http_parse.c:108`） | `src/network/http.cpp:2040-2096`（serve_connection 读→路由→序列化→写） | 1.1136×，差 1.24% 吞吐；需 ≤1.1× | 减少每请求解析/分配固定开销（N2–N5），不碰协议语义 | M | ✅ 目标 |
| N2 | 头部**重复校验**（nginx 单遍状态机 vs 两遍） | 解析器 `http.cpp:606-630` 已校验 name/value，随后 `Headers::add`（`:290`）再跑 `valid_header_name`+`valid_header_value` 全量扫描 | 同一份头数据扫两遍，每头多 ~2 次字符循环 | 新增内部 `add_trusted`（仅 Parser friend），解析器前移校验一次；公共 `add()` 语义不变 | S | ✅ 做 |
| N3 | 头部**三次独立扫描**（`find("\r\n")` + `find(':')` + value 逐字节） | `http.cpp:607` `find("\r\n")`、`:609` `find(':')`、`:612-614` value CTL 循环、`find_first_of("\r\n")` 校验 name | 每头 3 次线性扫描 + 函数调用；`count_newlines`（`:115`）再全块扫一遍 | 单遍 `memchr('\n')` 定位行尾、行内 `memchr(':')`；value 校验改 256 项位图表；`reserve` 改估算，去掉 `count_newlines` | M | ✅ 做 |
| N4 | 方法名**长度分派**（nginx `:169 switch(p-m)`） | `parse_method` `http.cpp:263-273`：9 次 `string_view ==` 链 | GET 命中第 2 次，未知方法走满 9 次 | 先按长度 switch（3/4/5/6/7），再按首字符比较 | S | ✅ 做 |
| N5 | 静态路径**条件头零分配**（Beast 静态头名映射） | `Headers::get` `http.cpp:300` 每次返回 `std::string`；`StaticFiles::serve` 每请求调 4 次（`If-None-Match`/`If-Modified-Since`/`Range`/`If-Range`，`:1820-1875`） | 每请求 4 次线性扫描 + 4 次 string 构造（短值走 SSO，长值分配） | 新增 `get_view(name) -> string_view`（零分配），静态路径改用它；API 兼容新增 | S | ✅ 做 |
| N6 | 批量写 `writev`/`sendmsg` iov（libuv `stream.c:755 uv__try_write`） | 写路径单段 `SendAll`（`:2081`），小文件在 `Response::to_string` 内拼成一串（`:390` 注释），大文件 `sendfile(2)`（`:2093`） | 无 iov 入口：头 + 内存 body 只能先拷贝拼接；大 body 多一次 memcpy | `Socket::SendAllV(iovec*, n)`（socket 层）+ Response 提供 `header_view()/body_view()` | M | ❌ 后续（改 socket 公共头，跨 net 所有权） |
| N7 | 单轮读预算 + readv（libuv `uv__read:1045 count=32`） | `serve_connection` 固定 8 KiB 栈缓冲（`:2011`），每请求 `recv` 一次；`max_requests` 只限请求数 | 8 KiB 缓冲对超大头部要多次 recv；无单轮读次数预算（当前靠 `max_requests` 间接限制） | 缓冲提到 16 KiB + `recvmsg` 带 iov；每轮最多 32 次 recv | S–M | ❌ 后续（收益待长头/慢连接场景证明） |

## 二次滚动前的判定（阶段③输入）

1. **N2+N3+N4 是同一条热路径的三处重复劳动**，合并成「解析单遍化」一个 commit，避免三次改同一段代码、三次全量回归；
2. **N5 独立**（静态路径，语义面小），单独 commit，便于回滚；
3. **N6/N7 不动**：N6 要改 `Socket` 公共头（`include/go2cpp/network/socket.hpp` 属共享面，且 io agent 刚改过
   `io.cpp`/`platform` 改过 `socket_compat.hpp`），本轮只做只读适配会拖慢主线；N7 缺「长头/慢连接」实测证据，
   按「无证据不优化」裁剪；
4. N1 的 11.4% 空间**主要来自每请求解析固定开销**（L1-sim 4936 Ir 中头解析占大头），所以先做 N2–N4 再测 N1，
   不做无依据的 syscall 层改动。
