# 抖音 Go2Cpp 用户黑盒体验报告（第三轮）

- **测试站点**：http://8.148.80.173:30001/ （公网，PID 19544，最新版）
- **测试时间**：2026-11-30 17:49 – 18:10（Asia/Shanghai）
- **测试账号**：user01（山野小食光）、user02（背包客阿远）、user03（橘猫日记），密码均为 `Passw0rd!`
- **测试方式**：Python + Playwright，**headless Edge**，1440×900；只用浏览器点击/输入/截图，**未读代码、未调 API、未查数据库**
- **本轮定位**：只测上一轮未覆盖场景，重点是发布全流程、多用户互动、关注闭环、搜索边界、历史/稍后再看、夜间模式、断网与异常、长文本
- **一句话结论**：**“能刷不能发、互动不通知、夜间模式花屏”**——浏览/播放/历史等基础体验可用，但**发布链路 100% 阻断**，社交通知存在错发与漏发，夜间模式设置页不可读，普通用户还能进入审核后台。

---

## 〇、修复状态（2026-12-01 复核，全部已修）

> 复核环境：`feat/isolated` @ `e14f7d3a`（代码），本地 30011 端口 + headless Chromium。
> 命令：`DOUYIN_BASE=http://127.0.0.1:30011 python3 user/modules/app/douyin/scripts/verify_round3.py`
> 与 `BASE=http://127.0.0.1:30011 python3 user/modules/app/douyin/scripts/verify_round3_ui.py`。

| BUG | 状态 | 修复提交 | 复核证据（命令输出） |
|---|---|---|---|
| BUG-1 上传 100% 失败 / ffprobe 泄漏 | ✅ 已修 | `e14f7d3a`（错误脱敏）+ 服务器 ffmpeg 6.1.1 | `upload=202 video=86 transcode=done publish=200 in_feed=True`；伪 mp4 `status=400 detail=文件魔数不是 mp4/mov（拒绝伪装扩展名）` |
| BUG-2 无法取消关注 | ✅ 已修 | `e14f7d3a` | `DELETE=200 removed=True is_following=False`；UI `已关注->关注 fans 10->9 toast=已取消关注` |
| BUG-3 回复通知发给自己 | ✅ 已修 | `e14f7d3a` | `u01_reply=1 u02_wrong=0` |
| BUG-4 点赞不通知作者 | ✅ 已修 | `e14f7d3a` | `like_notify=4 unread 20->21` |
| BUG-5 夜间设置页白底白字 | ✅ 已修 | `e14f7d3a` + 本轮 `styles.css/app.js`（注销按钮 / 夜间按钮 / `--faint`） | 设置页 section 内对比度 <4.5 的元素 **0 个**（修前标题 1.11:1，现标题 16.38:1） |
| BUG-6 普通用户可进审核后台 | ✅ 已修 | `e14f7d3a` | 5 个 `/api/admin/*` 全部 `403`，`whoami=False`；UI 入口 `links=0`、直达 `#/admin` 显示「无权限」 |
| BUG-7 feed 混入坏视频 | ✅ 已修 | `e14f7d3a` | 插入缺文件 / 转码失败视频后 `in_feed=False/False` |
| BUG-8 断网页暴露内网信息 | ✅ 已修 | `e14f7d3a` | `leaks=[]`，页面显示「网络连接不可用 / 请检查网络连接后重试」 |
| BUG-9 新增粉丝无通知 | ✅ 已修 | `e14f7d3a` | `unread 22->23`，UI 侧 `通知含新粉丝` PASS |
| BUG-10 通知缺主语 | ✅ 已修 | `e14f7d3a` | UI `通知含点赞主语` / `通知含回复` PASS |
| BUG-11 空搜索无反馈 | ✅ 已修 | `e14f7d3a` | `search-submit` 空值 toast「请输入搜索关键词」 |
| BUG-12 发布按钮 disabled 无原因 | ✅ 已修 | `e14f7d3a` | 按钮 `title` 给出「请先选择视频文件 / 请先上传并保存草稿」 |
| BUG-13 弹窗 Esc 不关闭 | ✅ 已修 | `e14f7d3a` | 全局 `keydown` Esc → `closeModal()` |
| BUG-14 个人页无稍后再看入口 | ✅ 已修 | `e14f7d3a` | 个人页新增 `#/history?tab=later` |

**复核汇总**：后端 `total=8 passed=8 failed=0`；UI `total=16 passed=16 failed=0`，`CONSOLE_ERRORS=0 PAGE_ERRORS=0`。
本表由 2026-12-01 接任 agent 在本地 30011 端口实测填写；同日已在公网 30001 复验 16/16（见第七节），验完即关闭（用户要求不常驻）。

---

> 说明：受环境限制，Playwright 自带 Chromium headless shell 未安装，改用系统 Edge 的 headless 通道（`channel=msedge`），仍是 Playwright 无头模式，无窗口、不抢焦点。

---

## 一、场景覆盖总表（10 项）

| # | 场景 | 结果 | 关键证据 |
|---|---|---|---|
| 1 | 发布全流程（选 v001.mp4 → 标题/标签 → 上传 → 发布 → feed） | ❌ **P0 阻断**：上传即失败“ffprobe not found”，发布按钮始终灰 | `12_publish_ready.png`、`13_after_save_draft.png` |
| 2 | >60 分钟视频拒绝 | ✅ 上传区有明确提示：“短视频 ≤60 秒；长视频 1–60 分钟；超过 60 分钟不能上传”；未真传超大文件 | `05_publish_page.png`、`06_publish_before.png` |
| 3 | 多用户互动（评论→回复→通知；点赞→通知） | ❌ 评论/回复本身成功；**回复通知发给了回复者本人**；**点赞不通知作者** | `21`、`23`、`24`、`27`、`28`、`29` |
| 4 | 关注闭环（关注→粉丝+1→关注流） | ⚠️ 正向可用（user03 关注 user02：9→10 粉丝，关注流出现其作品）；**取消关注失败** | `20`、`53`、`68`、`69`、`70` |
| 5 | 搜索边界（空/超长/特殊字符/无结果） | ✅ 不崩、转义正确、空态完整；空提交无提示、标签仅支持预置 | `35`–`38`、`62`、`63` |
| 6 | 历史 / 稍后再看 | ✅ 播放 3 条后历史有 3 条且带进度；稍后再看列表 1 条；个人页菜单无“稍后再看”入口 | `48_history2.png`、`49_watchlater_tab.png` |
| 7 | 夜间 / 日间模式 | ❌ 多数页面深色正常；**设置页白底白字**，标题对比度 1.11:1 不可读 | `50_dark_settings.png`、`51_dark_*.png`、`52_day_settings.png` |
| 8 | 异常（快速刷新/后退前进/断网） | ⚠️ 刷新 5/5、前进后退正常；**断网错误页暴露开发命令和内网端口** | `54`、`55`、`56`、`57` |
| 9 | 长文本（200 字评论、100 字标题、50 字标签） | ⚠️ 200 字评论成功、标题 100 字截断且计数正确；**标签只有 18 个预置，无法输入 50 字标签** | `39_title_120.png`、`40_long_comment.png`、`05` |
| 10 | 权限与边角（审核后台/私信/粉丝列表） | ❌ 普通用户可进“审核后台”；私信为空壳；粉丝/关注列表数据一致 | `41_review_admin.png`、`65`、`66`、`67` |

**覆盖数量：10 项场景（≥8 达成）。**

---

## 二、新 Bug（9 个，按严重度排序）

### BUG-1（P0，阻断）发布视频 100% 失败：服务端缺 ffprobe，且把内部命令抛给用户

- **现象**：选择 1.7 MB / 8 秒的 `v001.mp4`，填好标题（13/100）、简介、`#旅行` 标签后，点“上传并保存草稿”，页面同时出现红色 toast 与页内红字：
  `上传失败：无法读取视频时长：ffprobe 失败: sh: 1: ffprobe: not found`
  “发布到 Feed”按钮从始至终 `disabled=true`；作品数仍为 2；刷新 feed 无新作品。
- **复现**：user01 登录 → `#/publish` → 选择视频 → 填标题/标签 → 点“上传并保存草稿”。
- **期望**：上传成功 → 转码/抽帧 → 生成草稿 → 可发布到 Feed；失败时应给用户可理解的提示（如“视频处理服务暂不可用，请稍后重试”），并提供“重试/保存草稿”入口。
- **实际**：核心发布链路完全不可用；错误信息直接暴露 shell 调用、`ffprobe` 缺失与内部实现；同一错误在 toast + 页内**重复展示**；发布按钮灰置且无任何原因说明。
- **影响**：所有创作者都无法发布，属最高优先级。
- **截图**：[12_publish_ready.png](/UserData/CodexWorkSpace/Go2cpp/.dsh_tmp/user-shots3/12_publish_ready.png)、[13_after_save_draft.png](/UserData/CodexWorkSpace/Go2cpp/.dsh_tmp/user-shots3/13_after_save_draft.png)
- **修复建议**：部署 ffmpeg/ffprobe（或改用浏览器端读取时长）；错误脱敏；失败可重试、草稿不丢。

### BUG-2（P1）无法取消关注：点“已关注”反而提示“已经关注过该作者”

- **现象**：user01 打开 user02 主页（已关注），点击“已关注”按钮：toast 显示 **“已经关注过该作者”**，按钮仍为“已关注”，粉丝数仍 9，刷新后依旧。反向验证：user03 首次关注 user02 成功，粉丝 9→10，按钮变“已关注”，关注流出现 user02 作品。
- **复现**：user01 → `#/profile/2` → 点“已关注”。
- **期望**：取消关注，按钮变“关注”，粉丝数 -1，关注流移除该作者。
- **实际**：取消动作调用了“关注”接口；界面用绿色成功态提示掩盖了失败，用户无法取关。
- **截图**：[53_unfollow.png](/UserData/CodexWorkSpace/Go2cpp/.dsh_tmp/user-shots3/53_unfollow.png)、[68_user03_follow.png](/UserData/CodexWorkSpace/Go2cpp/.dsh_tmp/user-shots3/68_user03_follow.png)
- **影响**：关注关系只能增不能减，推荐/关注流会被永久污染。

### BUG-3（P1）回复通知发给了回复者本人，被回复者收不到

- **现象**：user01 在 `#/video/2` 评论“U3评论A 黑盒体验”；user02 回复“U3回复B 收到啦”。随后 **user02（回复者）** 的消息中心顶部出现“**背包客阿远 回复了你的评论 · 刚刚**”；**user01（被回复者）** 消息中心仍是 6 条未读，最新一条仍是 29 分钟前的旧回复，没有本次通知。
- **复现**：user01 评论 → user02 回复 → 分别打开 `#/messages`。
- **期望**：被回复的 user01 收到“背包客阿远 回复了你的评论”；回复者不应收到“自己回复自己”的通知。
- **实际**：通知收件人写反；原作者无感知，回复者收到莫名其妙的自我通知。评论通知本身是正常的（user02 收到了“山野小食光 评论了你的视频 · 刚刚”）。
- **截图**：[27_u02_msg_comment.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/27_u02_msg_comment.png)、[24_u01_msg_reply.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/24_u01_msg_reply.png)
- **影响**：评论区的“回复”闭环断裂，互动意愿受挫。

### BUG-4（P1）点赞作品不通知作者

- **现象**：user02 打开 user01 的 `#/video/31`，点赞后计数 2→3，toast“点赞成功”。user01 重新加载 `#/messages`：仍是“未读 6”，列表无任何新增“赞了你的作品”，刷新两次均无。
- **复现**：user02 点赞 user01 视频 → user01 打开消息页。
- **期望**：作者收到“背包客阿远 赞了你的作品”（可聚合、可关闭）。
- **实际**：无通知；且消息中心历史里的点赞通知还缺用户名（见 BUG-9），作者既不知道“有没有人赞”，也不知道“是谁赞”。
- **截图**：[28_u02_relike.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/28_u02_relike.png)、[29_u01_msg_relike.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/29_u01_msg_relike.png)

### BUG-5（P1）夜间模式设置页“白底白字”，关键标题对比度仅 1.11:1

- **现象**：设置页切到夜间后，页面 body 变 `rgb(10,10,15)`，但“外观 / 观看 / 隐私 / 修改密码”等卡片仍是纯白底 `rgb(255,255,255)`，标题文字 `rgb(243,243,248)` → **对比度 1.11:1**（几乎不可见）；“日间模式适合白天/户外…”灰字 2.74:1；“修改密码/账号安全”区块同样不可读。其余页面（feed / search / video / messages / profile / history）深色正常，正文对比度 4.0–18.9。
- **复现**：设置 → 点“🌙 夜间” → 观察设置页（无需刷新）。
- **期望**：所有卡片使用深色底、文字对背景 ≥4.5:1；交互控件同步深色。
- **实际**：只改了 body 和部分组件，设置页卡片/输入框区域形成“白底白字”的混合主题，用户看不清“修改密码”“保存隐私设置”等高风险操作。
- **截图**：[50_dark_settings.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/50_dark_settings.png)、[51_dark_feed.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/51_dark_feed.png)、[52_day_settings.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/52_day_settings.png)
- **影响**：夜间模式下设置页基本不可用，误触“注销/退出”风险上升。

### BUG-6（P2）普通用户可进入“审核后台”，页面自己写着“仅管理员”

- **现象**：user01 的“我”页菜单出现“审核后台”；点击进入 `#/admin/review`，页头显示“审核后台 / 人审队列 + 举报处理（**仅管理员**）”，可切换“人审队列/举报处理”；设置页还有“进入管理后台”按钮。当前队列为 0，但页面与入口对普通用户完全开放。
- **复现**：user01 → `#/profile/1` → 点“审核后台”。
- **期望**：普通用户不可见入口；直接访问应 403/跳转首页。
- **实际**：入口可见、页面可进、无任何权限拦截或提示。
- **截图**：[41_review_admin.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/41_review_admin.png)、[46_settings.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/46_settings.png)
- **影响**：权限边界缺失；若后续队列有数据，存在越权审核/举报处理风险。

### BUG-7（P2）推荐流混入坏视频：详情“视频加载失败”，封面 404

- **现象**：首页首条 `#/video/63`（E2E 上传 027406）详情页播放器位置显示“**视频加载失败**”，下面一行直接是相对路径 `media/videos/e1fd8e5af27a27ad_t.mp4`；该视频封面请求 `/media/covers/e1fd8e5af27a27ad.jpg` 返回 404（console 两条 404）；无重试按钮、无失败原因、无占位图。
- **复现**：登录 → feed 首条点开。
- **期望**：转码失败/文件缺失的视频不进入推荐；或展示“视频暂不可用”+ 重试/反馈；封面缺失用默认占位图。
- **实际**：不可播放内容进入推荐首位，用户点开即失败，且暴露内部相对路径。
- **截图**：[14_video_detail.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/14_video_detail.png)、[11_feed_after_upload.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/11_feed_after_upload.png)

### BUG-8（P2）断网错误页暴露开发指令与内网端口

- **现象**：断网后点击视频，详情页显示：
  `! 加载失败` / `Failed to fetch` / `重试` / **“如果持续失败，请确认 douyin --serve 运行在 127.0.0.1:30080”**。
- **复现**：登录 → feed → `context.set_offline(True)` → 点任意视频。
- **期望**：面向用户的“网络连接不可用，请检查网络后重试”，自动重试/降级缓存；不应出现英文原始错误、启动命令、本地端口。
- **实际**：把开发者排障信息直接展示给普通用户，且 `127.0.0.1:30080` 对公网用户毫无意义。
- **截图**：[57_offline_click.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/57_offline_click.png)、[56_offline.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/56_offline.png)

### BUG-9（P2）新增粉丝没有任何通知

- **现象**：user03 首次关注 user02（粉丝 9→10，按钮变“已关注”，提示“关注成功”）；user02 的消息中心“未读 12”不变，列表无“关注了你”，刷新后仍无。对比：评论会生成通知，关注不会。
- **复现**：user03 关注 user02 → user02 打开消息页。
- **期望**：创作者收到“橘猫日记 关注了你”（可关闭/聚合）。
- **实际**：粉丝增长完全静默，创作者无法感知。
- **截图**：[69_u02_fans_plus1.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/69_u02_fans_plus1.png)、[27_u02_msg_comment.png](/UserData/CodexWorkSpace/Go2Cpp/.dsh_tmp/user-shots3/27_u02_msg_comment.png)

### 其他较小问题（P3，可一并修）

| 编号 | 问题 | 证据 |
|---|---|---|
| BUG-10 | 历史通知缺主语：“♥ 赞了你的作品”“回复了你的评论”没有用户名，无法判断是谁 | `15_messages.png` |
| BUG-11 | 搜索框为空时点“搜索”无任何反馈（不提示、不跳转），用户不知道是没输入还是坏了 | `35_search_empty.png` |
| BUG-12 | “发布到 Feed”在上传前一直 disabled，界面没有“请先上传草稿”的就近说明（只有一行小字）；`aria` 上也无原因 | `12_publish_ready.png` |
| BUG-13 | 举报弹窗按 Esc 不关闭（需点“取消”），分享弹窗同样只能点按钮 | `60_report.png`、`59_share.png` |
| BUG-14 | 个人主页菜单无“稍后再看”入口，用户只能绕到“观看历史”页再切 Tab | `04_profile.png`、`49_watchlater_tab.png` |

---

## 三、新功能建议（8 条，用户视角）

| # | 建议 | 为什么想要（用户视角） | 优先级 |
|---|---|---|---|
| F1 | **上传可靠性中心**：失败自动重试、断点续传、转码进度、草稿自动保存/恢复 | 本轮上传直接失败，且失败后没有“重试”按钮，选好的文件/标题/标签只能重来；对创作者来说这是“丢作品”的恐惧 | **P0** |
| F2 | **评论表情 / 图片 / GIF** | 现在只能打 200 字纯文本，评论区氛围很干；表情能表达语气，图片能补充“同款/求助” | P1 |
| F3 | **@提及 + 被提及通知** | 回复只能顺着单条评论，跨评论叫人只能靠对方自己刷到；@ 能把人拉回对话，也能做“朋友来看看” | P1 |
| F4 | **私信** | 消息页已有“私信”Tab，但点进去是“还没有私信”；分享弹窗还写着“站内转发可在消息页粘贴”，实际没有入口 | P1 |
| F5 | **收藏夹分类 / 合集** | 收藏目前只有一个总列表，看的多了找不到；历史/稍后再看都有 Tab，收藏也应该能按“健身/菜谱/旅行”分组 | P2 |
| F6 | **视频下载 / 离线缓存** | 通勤、地铁、弱网时想提前存；现在断网点开只有“Failed to fetch”，没有可用的离线内容 | P2 |
| F7 | **青少年模式** | 家长需要限制使用时长、内容和私信；目前设置里只有隐私/密码/注销，没有青少年模式 | P1（合规） |
| F8 | **多语言（至少中英）** | 界面里已经混着“API 在线”“Failed to fetch”“PID/端口”等中英混杂文案，海外用户无法使用；语言切换也是出海基础 | P3 |

> 额外可选：**自定义标签**（发布页目前只有 18 个预置 checkbox，50 字标签根本无处输入，创作者无法表达细分题材）；**进度条拖动缩略图预览 + 长按倍速**（倍速与进度记忆已有，但拖动时没有预览）。

---

## 四、整体体验评分与最影响体验的 3 件事

**整体评分：5 / 10**

- 加分：feed 推荐/关注双流、视频播放与倍速、历史进度记忆、稍后再看、搜索空态与转义、粉丝/关注列表、点赞/收藏/举报弹窗都能用；页面整体观感统一。
- 扣分：核心发布链路完全不可用；社交通知错发/漏发；夜间模式设置页不可读；权限入口越权；错误页暴露开发信息。

**最影响体验的 3 件事：**

1. **发布 100% 失败**（BUG-1）：选好视频、填好标题，卡在“ffprobe not found”，发布按钮永远是灰的——这是创作者的第一道门，直接劝退。
2. **互动通知错发/漏发**（BUG-3/4/9）：回复通知发给回复者、点赞和关注不通知作者——用户做了互动却得不到反馈，社交闭环断掉。
3. **夜间模式设置页白底白字**（BUG-5）：切到夜间后设置页标题几乎看不见，修改密码/隐私/注销都在这个页面，既难用又危险。

---

## 五、数据副作用与未做事项

### 本轮真实写入（均已记录，供后续清理）

- user01 在 `#/video/2` 新增 1 条评论（“U3评论A 黑盒体验”）与 1 条 200 字长评论（“长评论测试啊…”）。
- user02 在 `#/video/2` 新增 1 条回复（“U3回复B 收到啦”）。
- user02 点赞 user01 的 `#/video/31`（2→3，最终保持点赞态）。
- user03 关注 user02（user02 粉丝 9→10）。
- user01 的 6 条通知被“全部已读”（6→0）。
- **上传**：仅对 `v001.mp4` 发起 1 次真实上传；因服务端 ffprobe 缺失而失败，**未生成视频/草稿，feed 与作品数未变化**。

### 未做 / 受限

- >60 分钟视频**未真传**（无超大文件，且上传会写库），仅确认上传页有明确提示。
- 未验证“上传成功后是否转码/抽帧/出现在 feed”——上传在第一步就失败，无法进入后续环节。
- 50 字标签无法测试：发布页只有 18 个预置标签 checkbox，没有自定义标签输入框（已记为功能缺口）。
- 未做真实多设备并发、未测支付/直播等本版本不存在的模块。

---

## 六、截图索引（`/UserData/CodexWorkSpace/Go2cpp/.dsh_tmp/user-shots3/`）

| 场景 | 文件 |
|---|---|
| 发布页/60 分钟提示 | `05_publish_page.png`、`06_publish_before.png`、`12_publish_ready.png` |
| 上传失败（核心证据） | `13_after_save_draft.png` |
| 取消关注失败 | `53_unfollow.png`、`68_user03_follow.png`、`69_u02_fans_plus1.png` |
| 回复通知错发/漏发 | `21_u01_comment.png`、`23_u02_reply_done.png`、`24_u01_msg_reply.png`、`27_u02_msg_comment.png` |
| 点赞无通知 | `28_u02_relike.png`、`29_u01_msg_relike.png` |
| 夜间模式对比 | `50_dark_settings.png`、`51_dark_feed.png`、`51_dark_messages.png`、`52_day_settings.png` |
| 审核后台越权 | `41_review_admin.png`、`46_settings.png` |
| 坏视频 | `14_video_detail.png`、`11_feed_after_upload.png` |
| 断网错误 | `56_offline.png`、`57_offline_click.png` |
| 搜索边界 | `35_search_empty.png`、`36_search_long.png`、`37_search_special.png`、`38_search_noresult.png`、`62_search_user.png` |
| 长文本 | `39_title_120.png`、`40_long_comment.png` |
| 历史/稍后再看 | `43_history.png`、`48_history2.png`、`49_watchlater_tab.png` |
| 刷新/前进后退 | `54_rapid_refresh.png`、`55_back_forward.png` |
| 私信/粉丝列表 | `65_followers.png`、`66_following.png`、`67_dm.png` |

---

*报告完。所有结论均来自 2026-11-30 当轮 Playwright headless 实际操作与截图；未读取项目代码、文档或数据库。*


---

## 七、公网复验（2026-12-01，部署 → 16/16 → 关闭）

- **部署版本**：`4bb301f9`（二进制由 `e14f7d3a` 构建，static 取最新 `app.js/styles.css/index.html` + 本地 `data/douyin.db`）。
- **首跑结果**：UI `16/16 PASS`，但 `CONSOLE_ERRORS=11`——11 个 `/media/covers/*.jpg` 返回 404。
- **根因**：部署包只打包了二进制 + 3 个静态文件 + db，**没带 media 差量**；本地 media 3752 videos / 1905 covers，服务器 3715 / 1887，缺的正是本地测试上传产生的封面（新 db 记录引用了服务器上不存在的文件）。
- **处置**：`rsync -a --ignore-existing data/media/ root@…:/opt/douyin/user/modules/app/douyin/data/media/` 补传 71 MB（37 videos + 18 covers）；抽查 `a2e089d43f58b116`、`2c2d93636e553d6c`、`c0356222dc1d3b10` 三个封面均 `200`。
- **复跑结果**：`16/16 PASS`、`CONSOLE_ERRORS=0 PAGE_ERRORS=0`，含取关、403、夜间对比度、断网、上传→转码→发布→feed、三类通知。
- **收尾**：`pkill -x douyin` + `pgrep -x douyin` → `no_douyin`，30001 无监听（已关闭，不常驻）。
- **教训（写入部署清单）**：以后部署必须同步 `data/media/` 差量（`rsync --ignore-existing`），否则新 db 引用的封面/视频在服务器 404；仅打包 db 不够。

*公网复验证据：`CONSOLE_ERRORS=0 PAGE_ERRORS=0 SUMMARY total=16 passed=16 failed=0`。*

---

## 八、e2e 基线复核（2026-12-01，线 A，纯复核）

- **环境**：`feat/isolated` @ `b6469b9f`；`.build-p204` 二进制（`ninja -C .build-p204 -j2 douyin` → `no work to do`）；本地端口 30080。
- **健康**：`/healthz` → `200`；启动日志 `HTTP 服务已启动: http://127.0.0.1:30080（API 95 条）`。
- **e2e 全流程**：`python3 scripts/e2e_flow.py` → 注册/登录 → 上传 → 发布 #91 → 评论 `0 -> 1` → 收藏 → 通知 `1 -> 0 -> 0` → 改资料 → 登出；`CONSOLE_ERRORS 0 PAGE_ERRORS 0 HTTP_ERRORS 0`。
- **社交回归**：`python3 scripts/regression_social.py` → `checks=70 failures=0`，`PASS social regression`。
- **反向验证**：`pkill -x douyin` 后 `/healthz` → `000`，e2e 报 `Page.goto: net::ERR_CONNECTION_REFUSED at http://127.0.0.1:30080/#/login`；重启后复跑再次 `CONSOLE_ERRORS 0 PAGE_ERRORS 0 HTTP_ERRORS 0`，证明脚本真实走 HTTP、非空跑。
- **收尾**：`pkill -x douyin`；`pgrep -x douyin` 无输出，30080 无监听。
- **结论**：完整 e2e 基线与社交回归均通过；本轮无功能改动、无提交。
- **环境坑**：本 WSL 登录 shell 中 `$?` 恒为 `0`（`false; echo $?` 亦为 0），退出码不可用于判定成败；本次一律以输出文本为准。
