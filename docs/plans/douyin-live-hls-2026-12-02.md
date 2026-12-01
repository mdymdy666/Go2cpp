# 抖音直播 HLS 本地演示（2026-12-02）

> 定位：**只验证「HLS 播放链路」**，不是真实推流。真实推流（RTMP → MediaMTX → HLS）
> 仍受外部组件获取限制，见 `docs/plans/douyin-live-phase2-2026-12-01.md`。

## 一、方案

- 切片：ffmpeg 读本地 `data/media/videos/v001.mp4`，`-re -stream_loop -1 -c copy`
  每 2s 切一片；`-hls_list_size 8` + `delete_segments` 形成滚动直播窗口。
- 清单：`data/media/live/demo.m3u8`（临时产物，验证结束整目录删除，不提交）。
- 播放：直播间 `#/live/<id>?hls=1` 时，前端动态加载
  `static/vendor/hls.min.js`（hls.js 1.5.18，414359 B，sha256 `5ff2d714…`），
  `Hls.loadSource()` + `attachMedia()` 接管 `<video>`。
- 标注：播放器角标「HLS 演示流（本地切片）」，下方提示「不含真实主播推流端」，
  避免与真实直播混淆。
- 降级：脚本 404 / 浏览器无 MSE / manifest 或分片 fatal → 回退原 mp4 占位并 toast；
  原有 2s 弹幕 + 在线数轮询完全不动。

## 二、与真实推流的区别

| 维度 | 本演示 | 真实推流 |
|---|---|---|
| 输入 | 本地 mp4 循环 | 主播 RTMP 推流 |
| 媒体服务器 | 无，ffmpeg 直接切 HLS | MediaMTX / SRS |
| 延迟 | 约 2–4s（切片窗口） | 目标 <10s，可调 |
| 生命周期 | 验证脚本临时生成，结束删除 | 常驻或按需推流会话 |
| 能证明什么 | hls.js 能播本地 HLS | 才叫直播 |

## 三、限制

- 没有主播推流端；切片由本地文件 loop 生成，内容固定，不能互动推流。
- 没有媒体服务器、鉴权、多码率、时移、录制。
- 服务端 MIME 表没有 `.m3u8`/`.ts`，实测返回 `application/octet-stream`；
  hls.js 按字节解析，不受影响；Safari 原生 HLS 会依赖正确 MIME，本演示不覆盖。

## 四、复跑

```bash
cd /UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin
python3 scripts/verify_hls.py
# 期望 checks=12 failures=0；截图 ../../../../.dsh_tmp/u13-shots/live-hls.png
ls data/media/live 2>&1   # 应报 No such file or directory
```

手动验证：用 30097 隔离配置起服务、开播后，浏览器打开
`http://127.0.0.1:30097/#/live/<id>?hls=1`；不带 `?hls=1` 仍是原 mp4 占位。
