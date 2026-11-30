# A10 · 9 个 standalone whole-archive 缝合验证

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 报告日期 2026-11-30；实测 2026-11-29 19:30–19:45 +08:00
- 真树 `/UserData/CodexWorkSpace/Go2cpp`，分支 `feat/isolated`，HEAD `5ae620a`
- 环境 WSL2 Ubuntu，g++ Release 静态库（2026-11-29 18:46–19:02 构建）

## 1. 9 库清单（均在 `<module>-standalone/build/`，单位 B）
json libjson.a 371998 · hash libhash.a 101472 · error liberror.a 73472 · frame libframe.a 44790
net libnet.a 2479392 · concurrency libconcurrency.a 1467228 · p2p libp2p.a 975140
media libmedia.a 1674920 · bento libg2cbento.a 99912

## 2. 链接（/tmp/stitch/stitch_main.cpp）
```
g++ -std=c++17 -O2 -g -o stitch_demo stitch_main.cpp \
  -I{json,hash,error,frame,net,concurrency,p2p,media,bento}-standalone/include \
  -Wl,--whole-archive <上述 9 个 .a> -Wl,--no-whole-archive \
  -lpthread -ldl -lrt -lavcodec -lavutil -lswresample -lssl -lcrypto \
  -lX11 -lXext -lXrandr -lSDL2
```
- **链接 rc=0**（红/绿见 §5）。
- 外部依赖原因：whole-archive 拉入 media 的 `video_codec.cpp.o`、`capture_x11.cpp.o`、`render.cpp.o`，需 FFmpeg/OpenSSL/X11/SDL2；demo 运行时不进入这些路径。

## 3. 运行（rc=0）
```
[json] ok=1 name=stitch version=9   [hash] sha256(abc)=ba7816bf ok=1
[error] ok=1 msg=stitch-error       [frame] ok=1 bytes=22
[net] udp_socket_ok=1               [concurrency] channel_ok=1
[p2p] ok=1 wire=40                  [media] ok=1 keys=1 srtp_bytes=38
[bento] ok=1 bytes=52               stitch failures=0
```

## 4. 符号与体积
- `nm -C stitch_demo | grep " g2c" | wc -l` → **6040**；9 命名空间均命中（出现次数）：
  bento 213 / concurrency 2669 / error 274 / frame 77 / hash 134 / json 687 / media 3340 / net 4186 / p2p 1974
- mangled 真重名：强 `T`=0、弱 `W`=0 → **无符号冲突**；`nm -C` 的 410 条“重复”是 C1/C2 变体 demangle 同名。
- `size` text 2879208 / data 24305 / bss 26424 / dec 2929937；文件 **6,947,704 B**（sha256 `4b9472a2…a6d1fc`）。

## 5. 冲突与修复
- 冲突：`net/platform/net_types.hpp` 与 `p2p/detail/platform/net_types.hpp` 各定义同名全局 inline（`kInvalidSocket`、`ToNative`、`CloseSocket`、`Send/Recv/SendTo/RecvFrom`、`SetSockOpt/GetSockOpt`、`PollSocketOnce/PollSocketsOnce`），同 TU 包含即 12 条 redefinition。
- 修复：两份头各加共享 include guard `G2C_SHARED_PLATFORM_NET_TYPES_HPP`（同一 TU 只展开首份；单库构建/单独链接不变）。
- 变异：移除 p2p 侧 guard → 链接失败 8 条 error（`/tmp/stitch/build_red.log`）；恢复 → rc=0、demo 全绿。

## 6. 与任务预期的偏差
- `concurrency/channel.hpp`、`p2p/stun.hpp` 不存在：改用 `channel_data_plane.hpp`（`MakeChannel<int>`）与 `stun_message.hpp`（`BuildBindingRequestWire`+`ParseStunMessageView`）。
- `net/io.hpp` 为兼容转发头（→ `net/network/io.hpp`）；bento 头为 `g2cbento/net/frame.hpp`。

## 7. 复现
`wsl bash -lc 'bash /tmp/stitch/build_stitch.sh && /tmp/stitch/stitch_demo'`
源码/脚本/二进制/红日志保留 `/tmp/stitch/`；`.dsh_tmp` 临时文件已清理。
