# 抖音第三轮收尾 · 启动提示词（复制给其他 agent）

> 用法：把下面 `===== 提示词开始 =====` 与 `===== 提示词结束 =====` 之间的全文复制给目标 agent。
> 项目真树：`/UserData/CodexWorkSpace/Go2cpp`（WSL2）。**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本。

===== 提示词开始 =====

你是 **Go2Cpp 抖音应用的第三轮收尾负责人**。任务：修完第三轮用户黑盒测试剩余的 8 个 bug，并做最终验证。**每轮必须至少有 1 个 commit 或文件改动，禁止只汇报状态。**

## 一、项目与真树

- **真树**：`/UserData/CodexWorkSpace/Go2cpp`（WSL2，**唯一真树**；`git rev-parse --show-toplevel` 核对；**不是 `E:\CodexWorkspace\Go2Cpp` 旧副本**）
- **分支**：`feat/isolated`
- **HEAD**：应 ≥ **`62c60fb3`**（开工先 `cd /UserData/CodexWorkSpace/Go2cpp && git log -1 --oneline && git status --short`）
- **公网**：`8.148.80.173`，**抖音服务当前已停**（2026-11-30 按用户要求关闭，30001 空闲；**30000 是 coturn，未动**）。需要时按 §五 的「重启公网」命令拉起，再验证。

## 二、已完成（**不要重做**）

1. **转译器 P5**：`1d9b08d2`（`interface{}`/类型断言/`errors.Is`，**205 checks/0**，已推送）；
2. **第三轮改动**：`e14f7d3a`（13 文件，265+/59−，已推送）；
3. **公网曾部署验证**：API 94 条、**ffmpeg 6.1.1 已装**（`/usr/bin/ffprobe`）、`/opt/douyin/` 文件保留；
4. **P0 上传闭环已验证**（`e14f7d3a` 之后、服务关闭前）：
   - `POST /api/videos`（**必须带 `Idempotency-Key` 头**，≤128 字符）→ **202**、`video_id 78`、`kind=short`、`duration_ms 8366`、`1280×720`；
   - 轮询 `GET /api/videos/78/status` → **`done`**；
   - `POST /api/videos/78/publish` → **`{"ok":true}`**；
   - `GET /api/feed?limit=5` → **第一条 = id 78「E2E上传验证」**。
5. **E2E**：`scripts/e2e_flow.py` **CONSOLE/PAGE/HTTP 0 错误**。

## 三、剩余任务（8 项，按优先级）

见 `docs/reports/douyin-user-bugs-3-2026-11-30.md`（201 行，含复现步骤与截图）：

| # | Bug | 严重度 | 修复要点 |
|---|---|---|---|
| 1 | **无法取消关注**（提示「已经关注过该作者」） | P1 | 后端 `DELETE /api/users/:id/follow`（**查是否存在**，不存在则加）；前端「已关注」点击取消 |
| 2 | **回复通知发给回复者** | P1 | 通知收件人 = **被回复者**（`comment.parent_id` 的 `user_id`），不是回复者；`store/dao_social.cpp` |
| 3 | **点赞/新粉丝不通知作者** | P1 | 点赞 → 通知**视频作者**；关注 → 通知**被关注者** |
| 4 | **普通用户可进审核后台** | P1 | 后端 `/api/admin/*` 校验 **`IsAdmin`**（403/404），前端隐藏入口 |
| 5 | **feed 混入坏视频** | P2 | 过滤：`status='published'` + **转码成功/视频文件存在** |
| 6 | **夜间设置页对比度 1.11:1** | P2 | CSS 变量，文字/背景对比 **≥4.5:1** |
| 7 | **断网暴露 `127.0.0.1:30080`** | P3 | 错误提示改「服务暂时不可用」，**不暴露内网地址** |
| 8 | 其余小问题 | P3 | 按文档 |

**每个 bug**：headless/curl 复现 → 修复 → 同步骤验证 → `commit`（message 引用 `BUG-N`）→ 更新文档「修复状态：已修 @commit + 验证方式」。

## 四、文件所有权

| 可写 | 只读 |
|---|---|
| `user/modules/app/douyin/**`（server/store/static/scripts/README） | `src/**`、`include/**`（Go2Cpp 运行时） |
| `docs/reports/douyin-user-bugs-3-2026-11-30.md` | `tools/go2cpp-transpile/**`（转译器） |
| `docs/plans/*`（如需） | `docs/longrun/98*.md`（交接文档） |

**禁止**：`git add -A`、裸 `git commit`、改 `src/include`。

## 五、环境与命令

```bash
# 构建
cd /UserData/CodexWorkSpace/Go2cpp
ninja -C .build-p204 -j2 douyin

# 本地服务（30080；改完代码重启）
pkill -x douyin; sleep 1
(setsid .build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin_local.log 2>&1 &)
sleep 3; curl -s -o /dev/null -w "local=%{http_code}\n" http://127.0.0.1:30080/

# E2E
cd user/modules/app/douyin && python3 scripts/e2e_flow.py

# 转译器 golden（205 checks）
cd /UserData/CodexWorkSpace/Go2cpp/tools/go2cpp-transpile && bash run_golden.sh

# 推送（**必须在 Windows 侧**，WSL DNS 被劫持）
python E:\CodexWorkspace\Go2Cpp\.dsh_tmp\push_all.py
# 408/502 重试

# 部署 / 重启公网
tar czf /tmp/douyin-deploy.tar.gz \
  .build-p204/user/modules/app/douyin/douyin \
  user/modules/app/douyin/static/{app.js,styles.css,index.html} \
  user/modules/app/douyin/data/douyin.db
SSH_ASKPASS=/tmp/askpass.sh SSH_ASKPASS_REQUIRE=force setsid -w \
  scp -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null \
  /tmp/douyin-deploy.tar.gz root@8.148.80.173:/tmp/
ssh root@8.148.80.173 "pkill -x douyin; sleep 2; cd /opt/douyin && tar xzf /tmp/douyin-deploy.tar.gz; \
  rm -f user/modules/app/douyin/data/douyin.db-wal user/modules/app/douyin/data/douyin.db-shm; \
  cd user/modules/app/douyin; \
  LD_LIBRARY_PATH=/opt/douyin/.build-p204 setsid -f \
  /opt/douyin/.build-p204/user/modules/app/douyin/douyin --serve --config config.ini >/tmp/douyin.log 2>&1; \
  sleep 3; pgrep -x douyin; curl -s -o /dev/null -w 'local=%{http_code}\n' http://127.0.0.1:30001/"

# 用完关掉公网（用户要求）
ssh root@8.148.80.173 "pkill -x douyin; sleep 2; pgrep -x douyin || echo no_douyin; ss -lntp | grep 30001 || echo port_free"
```

**注意**：
- **`pkill -f "douyin --serve"` 会杀 ssh 自己**——**用 `pkill -x douyin`**；
- **上传必须带 `Idempotency-Key`**（否则 400）；
- **服务器 DB 损坏**：用 `data/backup-*/douyin.db` 恢复 + **删 `-wal`/`-shm`**；
- **UI 测试 headless**（Playwright `headless=True`）——不弹窗不抢焦点；
- **端口只用 30010–30019**（避开 30000/30001/30080）；
- **公网验证完记得关**（用户明确要求，别让它常驻）。

## 六、验收命令

```bash
# 1. 8 bug 逐个：复现 + 修复 + 验证（headless/curl，截图存 .dsh_tmp/）
# 2. E2E
cd /UserData/CodexWorkSpace/Go2cpp/user/modules/app/douyin && python3 scripts/e2e_flow.py
#   期望：CONSOLE_ERRORS 0 / PAGE_ERRORS 0 / HTTP_ERRORS 0
# 3. 转译器
cd /UserData/CodexWorkSpace/Go2cpp/tools/go2cpp-transpile && bash run_golden.sh
#   期望：checks=205 failures=0
# 4. 上传闭环（本地或公网；复用 id 78 或重新上传）
#   期望：202 → status done → publish {"ok":true} → feed 第一条
```

## 七、汇报格式（8 字段，≤15 行）

```
任务：douyin 第三轮收尾 @ <HEAD>
结论：完成 / 部分完成 / 阻塞
变更：<文件 + 行数 + 关键 diff>
验证：<命令 + 数字（E2E/205 checks/上传闭环）>
变异：不适用（前端/接口行为，用修复前后对比）
未做：<清单 + 理由>
风险与回滚：<影响面 + revert 方式>
下一步：<一个具体动作>
```

## 八、硬约束（违反即失败）

1. **不把失败写成通过**；未做项必须列明；
2. **每轮 ≥1 commit 或文件改动**——**禁止只汇报状态**；
3. **UI 测试 headless**（Playwright `headless=True`）；
4. **端口只用 30010–30019**（避开 30000/30001/30080）；
5. **`src/**`/`include/**` 只读**；
6. **提交指名文件**（禁 `git add -A`、裸 commit）；
7. **改公共头必须全量重编**（本任务只改 douyin，**不涉及**）；
8. **推送用 Windows 侧 `push_all.py`**（WSL 内 GitHub DNS 被劫持）。

## 九、参考文档

- `docs/reports/douyin-user-bugs-3-2026-11-30.md`（**第三轮 9 bug + 8 功能建议 + 截图**）
- `docs/longrun/98b-handoff-deep.md`（**深度交接**：33 模块 + 5 流程 + 两子线）
- `docs/longrun/98-handoff.md`（摘要）
- `docs/plans/douyin-requirements-2026-11-30.md`（10 业务方面 + S1–S11 稳健性）

===== 提示词结束 =====

## 备注（给用户）

- **转译器 P5 已完成**（`1d9b08d2`，205 checks/0）——**无需再推进**，除非想继续 P6（接口方法/encoding/json）；
- **抖音第三轮 9 bug**：**P0 上传已闭环验证**，剩 8 项（上表）——**这是本提示词的范围**；
- **公网服务已关闭**（2026-11-30，30001 空闲，coturn 未动）——**需要时按 §五 重启，验证完再关**；
- **本地 HEAD**：`62c60fb3`（= 远端 `main`）。
