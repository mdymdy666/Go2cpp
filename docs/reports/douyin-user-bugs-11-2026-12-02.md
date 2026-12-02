# 抖音黑盒用户测试 · 第十一轮（最终快照：HLS 演示 + 全功能回归）

- 日期：2026-12-02 09:20–09:42（Asia/Shanghai）
- 真树：`/UserData/CodexWorkSpace/Go2cpp`（不是 `E:\CodexWorkspace\Go2Cpp` 旧副本），HEAD `88cb59ab`（2026-12-02 09:03）；被测二进制 `.build-p204/user/modules/app/douyin/douyin`
- 环境：`--serve` `127.0.0.1:30010`，配置 `/tmp/u19.ini`，数据副本 `/tmp/douyin-u19`（`douyin.db` 副本 + `media` 软链），`workers=8`，`health=200`
- HLS 演示源：本地切片 `data/media/live/demo.m3u8`（ffmpeg 由 `videos/v001.mp4` 生成，2s/片）；测后已删除
- 账号：`user01 / Passw0rd!`（@山野小食光，非管理员；登录页可见演示账号）
- 浏览器：Playwright 无头 Chromium；桌面 1440×900、移动 390×844；仅点击/输入/截图，未读代码、未调 API、未查 DB
- 截图：`.dsh_tmp/u19-shots/` 共 12 张

## A. HLS 演示播放（2/2 通过）

| 编号 | 操作 | 期望 | 实际 | 截图 | 判定 |
|---|---|---|---|---|---|
| R11-A1 | 开播后访问 `#/live/1?hls=1` | 出现「HLS 演示流」标注 | 页面显示「**HLS 演示流（本地切片）**」；无 `hls_url` 时自动用本地切片，无报错 | [A1](<../../.dsh_tmp/u19-shots/R11-A1-hls-badge.png>) | 通过 |
| R11-A2 | 等待 ≤10s 读 `video.currentTime` | `currentTime > 0.5` 且播放中 | **`currentTime=1.64`**（首次采样即 1.64）；`paused=false`、`video` 1 个、`src=blob:`；console/page error 0 条 | [A2](<../../.dsh_tmp/u19-shots/R11-A2-hls-playing.png>) | 通过 |

- A 组替代证据（黑盒无变异）：`currentTime` 实测 `1.64`（>0.5）+ 「HLS 演示流（本地切片）」文案截图。

## B. 直播全链路（4/4 通过）

| 编号 | 操作 | 期望 | 实际 | 截图 | 判定 |
|---|---|---|---|---|---|
| R11-B1 | 房间输入框发 2 条弹幕（Enter） | 2 条上屏、输入框清空 | 「R11-B 弹幕一」「R11-B 弹幕二」均上屏；`input_value=''`；计数「弹幕 0→2」 | [B1](<../../.dsh_tmp/u19-shots/R11-B1-danmaku.png>) | 通过 |
| R11-B2 | 查看在线数 | 显示在线人数 | 「在线 1 人」 | [B1](<../../.dsh_tmp/u19-shots/R11-B1-danmaku.png>) | 通过 |
| R11-B3 | 点「结束直播」 | 状态变为已结束 | 「@山野小食光 · 直播已结束 · 弹幕 2」「直播已结束」 | — | 通过 |
| R11-B4 | 刷新并重进 `#/live/1` | 仍显示已结束 | reload 后 URL 不变，仍「直播已结束」，按钮组降级为「举报直播」 | [B3](<../../.dsh_tmp/u19-shots/R11-B3-reload.png>) | 通过 |

## C. 全功能快照（7/7 通过，1 项附 P3）

| 编号 | 操作 | 期望 | 实际 | 截图 | 判定 |
|---|---|---|---|---|---|
| R11-C1 | 未选文件进发布页 | 提交按钮禁用并提示 | 两按钮 `disabled=true`；title「请先选择视频文件」「请先上传并保存草稿」 | — | 通过 |
| R11-C2 | 视频 103 播放 3.4s 后刷新 | 播放数增长 | 「0播放」→ **「2播放」**（`currentTime=3.44`） | [C2](<../../.dsh_tmp/u19-shots/R11-C2-playcount.png>) | 通过 |
| R11-C3 | 消息页点审核通知 | 跳转到对应视频 | `#/messages` → **`#/video/89`** | [C3](<../../.dsh_tmp/u19-shots/R11-C3-notif.png>) | 通过 |
| R11-C4 | 详情页「私信」→ 发送「R11-C 私信测试」 | 消息发出 | 跳 `#/messages?dm=48`，显示「R11-C 私信测试 / 刚刚」 | [C4](<../../.dsh_tmp/u19-shots/R11-C4-dm.png>) | 通过 |
| R11-C5 | 搜索「数码拆解员」→ 用户 tab → 关注 | 关注成功 | 1 条结果（@user23）；按钮「关注」→**「已关注」** | [C5](<../../.dsh_tmp/u19-shots/R11-C5-follow.png>) | 通过 |
| R11-C6 | 举报：默认不选 → 提交；再选「垃圾广告」提交 | 默认无选中；toast 出现后消失 | 4 个 radio 默认全 `false`；未选提交提示「请选择举报原因」（3.6s 仍在，P3-1）；选「垃圾广告」提交 →「**举报已受理，回执 R-1（24 小时内处理）**」，3.7s 后消失 | [C6](<../../.dsh_tmp/u19-shots/R11-C6-report-modal.png>) [C6c](<../../.dsh_tmp/u19-shots/R11-C6c-submitted.png>) | 通过（附 P3） |
| R11-C7 | 设置页开启青少年模式 → 回首页 | 开关生效并提示 | checkbox `False→True`；首页横幅「青少年模式 · 已开启」 | — | 通过 |

## D. 移动端 + 异常（2/2 通过）

| 编号 | 操作 | 期望 | 实际 | 截图 | 判定 |
|---|---|---|---|---|---|
| R11-D1 | 390×844 打开直播页 | 无横向溢出 | `innerWidth=clientWidth=scrollWidth=bodyScrollWidth=390`；输入框 `282×41` 在视口内（x=16） | [D1](<../../.dsh_tmp/u19-shots/R11-D1-mobile-live.png>) | 通过 |
| R11-D2 | 断网（offline）发弹幕 | 有失败 toast | 「**发送失败：网络连接不可用，请检查网络后重试**」；输入框保留「R11-D 断网弹幕」 | [D2](<../../.dsh_tmp/u19-shots/R11-D2-offline-toast.png>) | 通过 |

## 问题清单

| 编号 | 级别 | 现象 | 证据 | 建议 |
|---|---|---|---|---|
| P3-1 | P3 | 举报弹窗未选原因点提交，提示「请选择举报原因」在 3.6s 后仍可见（不自动消失）；成功提交的 toast 正常消失 | `text=请选择举报原因` 在 0.35s 与 3.6s 均 `visible=true`；成功 toast 3.7s 后 `visible=false` | 校验提示与 toast 区分语义，或给校验提示同样加自动消失 |
| — | — | 无 P0 / P1 / P2 | — | — |

## 数据副作用（全部落在 `/tmp/douyin-u19` 副本）

- 新建 2 场直播：`#/live/1`（R11-A/B，已结束）、`#/live/2`（R11-D 移动端，已结束）
- 弹幕 2 条（R11-B 弹幕一/二）；断网弹幕未落库
- 私信 1 条：user01 → user48；关注 user23 1 次
- 视频 103：举报 1 次（垃圾广告，回执 R-1）、播放数 0→3
- user01 青少年模式：开启
- 真树 `data/` 未写入；仅临时 `data/media/live/`（已删）；服务已停；截图仅在 `.dsh_tmp/u19-shots/`

## 未完成项

| 项 | 状态 | 原因 |
|---|---|---|
| 真实 MediaMTX 推流（`?hls=1&hls_url=...`） | 未测 | 环境无 MediaMTX；已按预案用本地切片验证 HLS 播放 |

## 验收（自跑）

- `curl -s -o /dev/null -w '%{http_code}' http://127.0.0.1:30010/healthz` → **`200`**
- 浏览器操作数：**26 项**（登录 1、A 2、B 4、C 9、D 3、收尾 1，含开播/进房/发弹幕/刷新等）
- 截图：`.dsh_tmp/u19-shots/` **12 张**，路径均存在
- 收尾：`pgrep -f '/tmp/u19.ini'` 无输出（服务已停）；`ls data/media/live` → **不存在**
- 报告行数：见 `wc -l`（目标 ≤100）

## 备注

- HLS 演示为黑盒可发现：房间页明确提示「在房间地址后加 `?hls=1` 可切换本地 HLS 切片演示」。
- 上轮存疑的「视频 103 播放数 0→0」本轮已复现为 **0→2**（媒体可播放），不再成立为缺陷。
- 本轮为最终快照；A/B/C/D 四组 15 条全部执行，无 P0/P1/P2。

## 附：P3-1 修复（2026-12-02 09:4x 复核）

| 问题 | 状态 | 提交 | 验证 |
|---|---|---|---|
| P3-1 举报校验提示 3.6s 仍可见 | ✅ 已修 | `53f3a987` | `verify_f13.py` 12/0：提示 `show=false text='' visibility=hidden`（3.5s 后黑盒文本定位不可见）；成功 toast 同生命周期；`verify_f6 17/0`、`ui_matrix 109/0/0`、e2e 0/0/0 |

根因：toast 消失只做 `opacity:0`，节点占位、`role=status` 文本常驻——黑盒/读屏仍判「可见」；修法为 2.8s 移除 `.show` → 240ms 后清空 `textContent` + CSS `visibility:hidden`。
