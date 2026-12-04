-- Go2Cpp 抖音（短视频平台）数据契约 v1
-- 9 张业务表：users / videos / tags / video_tags / likes / comments / follows / favorites / notifications
-- 时间统一为 Unix 秒（INTEGER）；媒体路径相对 data/ 目录（如 media/videos/v001.mp4）。
-- 由 douyin 服务（go2cpp::storage::DB）与 scripts/seed_data.py 共用同一份 schema。

PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS users (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    username      TEXT    NOT NULL UNIQUE,              -- 登录名 user01..user30
    nickname      TEXT    NOT NULL UNIQUE,              -- 昵称（业务要求唯一，2-20 字符）
    password_hash TEXT    NOT NULL,                     -- sha256$<salt>$<hex>（演示态，见 README）
    avatar_path   TEXT    NOT NULL DEFAULT '',
    bio           TEXT    NOT NULL DEFAULT '',
    created_at    INTEGER NOT NULL,
    status        TEXT    NOT NULL DEFAULT 'active'
                  CHECK (status IN ('active', 'banned', 'deleted'))
);

CREATE INDEX IF NOT EXISTS idx_users_created ON users(created_at);

CREATE TABLE IF NOT EXISTS videos (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    author_id      INTEGER NOT NULL REFERENCES users(id),
    title          TEXT    NOT NULL,
    description    TEXT    NOT NULL DEFAULT '',
    video_path     TEXT    NOT NULL,                    -- 相对 data/ 的 mp4 路径
    cover_path     TEXT    NOT NULL,
    duration_ms    INTEGER NOT NULL,                    -- 5000..3600000（≤60 分钟）
    kind           TEXT    NOT NULL DEFAULT 'short',    -- short(≤60s)/long(1–60min)
    pinned_at      INTEGER NOT NULL DEFAULT 0,          -- 0=未置顶；>0=置顶时间戳（P2-7）
    width          INTEGER NOT NULL DEFAULT 0,
    height         INTEGER NOT NULL DEFAULT 0,
    video_codec    TEXT    NOT NULL DEFAULT 'h264',
    audio_codec    TEXT    NOT NULL DEFAULT 'aac',
    has_audio      INTEGER NOT NULL DEFAULT 1,          -- 1 = 含音轨（验收硬指标）
    status         TEXT    NOT NULL DEFAULT 'published'
                   CHECK (status IN ('draft', 'reviewing', 'published', 'rejected', 'deleted')),
    like_count     INTEGER NOT NULL DEFAULT 0,          -- 业务计数（0..500）
    comment_count  INTEGER NOT NULL DEFAULT 0,          -- 业务计数（0..50）
    favorite_count INTEGER NOT NULL DEFAULT 0,
    share_count    INTEGER NOT NULL DEFAULT 0,
    play_count     INTEGER NOT NULL DEFAULT 0,
    created_at     INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_videos_author  ON videos(author_id);
CREATE INDEX IF NOT EXISTS idx_videos_created ON videos(created_at);
CREATE INDEX IF NOT EXISTS idx_videos_status  ON videos(status, created_at);

CREATE TABLE IF NOT EXISTS tags (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    name        TEXT    NOT NULL UNIQUE,
    video_count INTEGER NOT NULL DEFAULT 0,
    created_at  INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_tags_name ON tags(name);

CREATE TABLE IF NOT EXISTS video_tags (
    video_id INTEGER NOT NULL REFERENCES videos(id) ON DELETE CASCADE,
    tag_id   INTEGER NOT NULL REFERENCES tags(id)   ON DELETE CASCADE,
    PRIMARY KEY (video_id, tag_id)
);

CREATE INDEX IF NOT EXISTS idx_video_tags_tag ON video_tags(tag_id);

CREATE TABLE IF NOT EXISTS likes (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    user_id    INTEGER NOT NULL REFERENCES users(id),
    video_id   INTEGER NOT NULL REFERENCES videos(id),
    created_at INTEGER NOT NULL,
    UNIQUE (user_id, video_id)                          -- 幂等：同一用户对同一视频只一行
);

CREATE INDEX IF NOT EXISTS idx_likes_video ON likes(video_id);
CREATE INDEX IF NOT EXISTS idx_likes_user  ON likes(user_id, created_at);

CREATE TABLE IF NOT EXISTS comments (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    video_id   INTEGER NOT NULL REFERENCES videos(id) ON DELETE CASCADE,
    user_id    INTEGER NOT NULL REFERENCES users(id),
    parent_id  INTEGER REFERENCES comments(id),         -- NULL = 一级评论
    content    TEXT    NOT NULL,
    like_count INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_comments_video  ON comments(video_id, created_at);
CREATE INDEX IF NOT EXISTS idx_comments_parent ON comments(parent_id);

CREATE TABLE IF NOT EXISTS follows (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    follower_id INTEGER NOT NULL REFERENCES users(id),
    followee_id INTEGER NOT NULL REFERENCES users(id),
    created_at  INTEGER NOT NULL,
    UNIQUE (follower_id, followee_id),                  -- 幂等关注
    CHECK (follower_id <> followee_id)
);

CREATE INDEX IF NOT EXISTS idx_follows_followee ON follows(followee_id);
CREATE INDEX IF NOT EXISTS idx_follows_follower ON follows(follower_id);

CREATE TABLE IF NOT EXISTS favorites (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    user_id    INTEGER NOT NULL REFERENCES users(id),
    video_id   INTEGER NOT NULL REFERENCES videos(id),
    folder     TEXT    NOT NULL DEFAULT '默认收藏夹',
    created_at INTEGER NOT NULL,
    UNIQUE (user_id, video_id)
);

CREATE INDEX IF NOT EXISTS idx_favorites_user  ON favorites(user_id, created_at);
CREATE INDEX IF NOT EXISTS idx_favorites_video ON favorites(video_id);

CREATE TABLE IF NOT EXISTS notifications (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    user_id    INTEGER NOT NULL REFERENCES users(id),   -- 接收者
    type       TEXT    NOT NULL
               CHECK (type IN ('like', 'comment', 'reply', 'follow', 'system', 'review')),
    actor_id   INTEGER REFERENCES users(id),            -- 触发者（system 为 NULL）
    video_id   INTEGER REFERENCES videos(id),
    content    TEXT    NOT NULL DEFAULT '',
    is_read    INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_notifications_user ON notifications(user_id, is_read, created_at);

-- schema 版本（S7.4 迁移用）
-- 直播 MVP（L1）：房间与弹幕；EnsureLiveSchema 亦幂等补齐。
-- last_heartbeat（H1 幽灵房修复）：主播房间页每 10s 上报一次；查询时把
-- status='live' 且 last_heartbeat 超过 100 分钟（6000s）的场次惰性标记 ended。
-- 刷新/关页/断网不结束直播；只有主播显式结束或超时才结束。
-- 新列带 default 0，旧库由 EnsureLiveSchema 幂等 ALTER 补齐（向后兼容）。
CREATE TABLE IF NOT EXISTS live_sessions (
    id             INTEGER PRIMARY KEY AUTOINCREMENT,
    host_id        INTEGER NOT NULL REFERENCES users(id),
    title          TEXT    NOT NULL DEFAULT '',
    status         TEXT    NOT NULL DEFAULT 'live' CHECK (status IN ('live', 'ended')),
    started_at     INTEGER NOT NULL,
    ended_at       INTEGER NOT NULL DEFAULT 0,
    viewer_count   INTEGER NOT NULL DEFAULT 0,
    last_heartbeat INTEGER NOT NULL DEFAULT 0
);

CREATE INDEX IF NOT EXISTS idx_live_status ON live_sessions(status, started_at);
-- 注意：last_heartbeat 的索引不在 schema.sql 建——旧库 live_sessions 已存在时
-- CREATE TABLE IF NOT EXISTS 不会补列，索引会因「no such column」导致启动失败。
-- 该索引由 store/dao.cpp 的 EnsureLiveSchema 在幂等 ALTER 之后创建。

CREATE TABLE IF NOT EXISTS live_messages (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    session_id INTEGER NOT NULL REFERENCES live_sessions(id) ON DELETE CASCADE,
    user_id    INTEGER NOT NULL REFERENCES users(id),
    content    TEXT    NOT NULL,
    created_at INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_live_msg ON live_messages(session_id, id);

-- 在线观众（L2）：last_seen 为最近一次 join 心跳的秒级时间戳；
-- viewer_count 只统计 last_seen > now-60 的 distinct user_id，不依赖内存 map。
CREATE TABLE IF NOT EXISTS live_viewers (
    session_id INTEGER NOT NULL REFERENCES live_sessions(id) ON DELETE CASCADE,
    user_id    INTEGER NOT NULL REFERENCES users(id),
    last_seen  INTEGER NOT NULL,
    PRIMARY KEY (session_id, user_id)
);

CREATE INDEX IF NOT EXISTS idx_live_viewers_seen ON live_viewers(session_id, last_seen);

-- 直播回放（G1）：直播场次 → 结束时生成的 videos.id，一对一；EnsureLiveSchema
-- 亦幂等补齐，兼容早于本轮创建的旧库。
CREATE TABLE IF NOT EXISTS live_replays (
    session_id INTEGER PRIMARY KEY,
    video_id   INTEGER NOT NULL,
    created_at INTEGER NOT NULL DEFAULT 0
);

-- 被下架的直播弹幕（L6）：只隐藏、不物理删除，保留原始弹幕用于审计/复核；
-- message_id UNIQUE 让「同一弹幕重复下架」幂等（INSERT OR IGNORE）。
-- EnsureLiveHideSchema 亦幂等补齐，兼容早于本轮创建的旧库。
CREATE TABLE IF NOT EXISTS hidden_live_messages (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    message_id INTEGER NOT NULL UNIQUE REFERENCES live_messages(id) ON DELETE CASCADE,
    session_id INTEGER NOT NULL REFERENCES live_sessions(id) ON DELETE CASCADE,
    hidden_by  INTEGER NOT NULL REFERENCES users(id),
    reason     TEXT    NOT NULL DEFAULT '',
    created_at INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_hidden_live_msg_session
    ON hidden_live_messages(session_id, message_id);

PRAGMA user_version = 2;

-- H45 视频弹幕：time_ms 是视频内时间点（毫秒），不是墙上时间；color 为 #RRGGBB。
-- 与直播弹幕（live_messages，按会话 + 实时）分开存：视频弹幕可回放、可增量拉取。
-- 最小可用：不做屏蔽词表 / 举报 / 密度分档（见 docs/reports/danmaku-2026-12-04.md）。
CREATE TABLE IF NOT EXISTS danmaku (
    id         INTEGER PRIMARY KEY AUTOINCREMENT,
    video_id   INTEGER NOT NULL REFERENCES videos(id) ON DELETE CASCADE,
    user_id    INTEGER NOT NULL REFERENCES users(id),
    content    TEXT    NOT NULL,
    time_ms    INTEGER NOT NULL,                        -- 0..duration_ms
    color      TEXT    NOT NULL DEFAULT '#ffffff',      -- #RRGGBB
    created_at INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_danmaku_video ON danmaku(video_id, id);

-- H48 视频合集：把一个用户的多个视频组织成**有序**列表（收藏是「单视频布尔」，
-- 合集是「多视频 + 顺序 + 标题/描述」，两者不是同一层能力，见
-- docs/reports/collections-2026-12-04.md「合集与话题/收藏的边界」）。
-- cover 允许为空：为空时接口回退第一个视频的封面，避免「新建合集没封面」的空态。
-- 成员表主键 (collection_id, video_id) 保证同一合集内不重复；position 从 1 递增。
CREATE TABLE IF NOT EXISTS collections (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    user_id     INTEGER NOT NULL REFERENCES users(id),
    title       TEXT    NOT NULL,
    description TEXT    NOT NULL DEFAULT '',
    cover       TEXT,
    created_at  INTEGER NOT NULL,
    updated_at  INTEGER NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_collections_user ON collections(user_id, created_at);

CREATE TABLE IF NOT EXISTS collection_videos (
    collection_id INTEGER NOT NULL REFERENCES collections(id) ON DELETE CASCADE,
    video_id      INTEGER NOT NULL REFERENCES videos(id) ON DELETE CASCADE,
    position      INTEGER NOT NULL,
    added_at      INTEGER NOT NULL,
    PRIMARY KEY (collection_id, video_id)
);

CREATE INDEX IF NOT EXISTS idx_collection_videos_pos
    ON collection_videos(collection_id, position);

-- ---- 本轮新增（v2：上传幂等键 + 转码状态） ----
-- 幂等键：同一用户 + 同一 scope + 同一 Idempotency-Key 只对应一个视频（S4.2）。
CREATE TABLE IF NOT EXISTS idempotency_keys (
    scope      TEXT    NOT NULL,
    key        TEXT    NOT NULL,
    user_id    INTEGER NOT NULL REFERENCES users(id),
    video_id   INTEGER NOT NULL REFERENCES videos(id),
    created_at INTEGER NOT NULL,
    PRIMARY KEY (scope, key)
);

CREATE INDEX IF NOT EXISTS idx_idempotency_user ON idempotency_keys(user_id, created_at);

-- 上传/转码状态：done = 已转码或原文件可用；pending = ffmpeg 不可用/失败（S6.3 队列边界见 README）。
CREATE TABLE IF NOT EXISTS video_uploads (
    video_id         INTEGER PRIMARY KEY REFERENCES videos(id) ON DELETE CASCADE,
    original_path    TEXT    NOT NULL DEFAULT '',
    transcode_status TEXT    NOT NULL DEFAULT 'pending'
                     CHECK (transcode_status IN ('pending', 'done', 'failed')),
    transcode_error  TEXT    NOT NULL DEFAULT '',
    created_at       INTEGER NOT NULL
);

PRAGMA user_version = 2;
