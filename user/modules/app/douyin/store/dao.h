// Go2Cpp 抖音骨架 —— DAO（只读查询 + 幂等写）。
//
// 所有 SQL 都显式写列名，不依赖 SELECT *；失败时返回空结果并置 LastError()，
// 不抛异常（与 go2cpp::storage 的错误风格一致）。
//
// 本轮（登录/上传/评论/收藏/已读）新增的方法实现集中在 store/dao_social.cpp，
// 与只读查询/点赞/关注分离，便于审查与回滚。
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "model/models.h"
#include "store/database.h"

namespace douyin {

struct Counts {
    std::int64_t users = 0;
    std::int64_t videos = 0;
    std::int64_t tags = 0;
    std::int64_t video_tags = 0;
    std::int64_t likes = 0;
    std::int64_t comments = 0;
    std::int64_t follows = 0;
    std::int64_t favorites = 0;
    std::int64_t notifications = 0;
};

/// @brief 用户主页聚合计数（videos/likes 来自其作品，followers/following 来自 follows）。
struct UserStats {
    std::int64_t videos = 0;
    std::int64_t likes = 0;
    std::int64_t followers = 0;
    std::int64_t following = 0;
};

/// @brief 创作者数据中心（H46）：已发布作品汇总 + 最近 N 天趋势 + 播放 Top5。
/// @note 播放趋势来自 analytics_events 的 play 埋点：videos.play_count 只有累计
///       值，没有时间维度，无法回溯「某天播放了多少」；缺埋点的日期返回 0。
struct CreatorStats {
    std::int64_t videos = 0;
    std::int64_t total_views = 0;
    std::int64_t total_likes = 0;
    std::int64_t followers = 0;
    std::int64_t following = 0;
    struct TrendDay {
        std::string date;  ///< YYYY-MM-DD（服务器本地时区）
        std::int64_t views = 0;
        std::int64_t likes = 0;
    };
    struct TopVideo {
        std::int64_t id = 0;
        std::string title;
        std::string cover;
        std::int64_t view_count = 0;
        std::int64_t like_count = 0;
    };
    std::vector<TrendDay> trend;
    std::vector<TopVideo> top_videos;
};

/// @brief 通知分页：items + 未读数（消息页红点）。
struct NotificationPage {
    std::vector<Notification> items;
    std::int64_t unread = 0;
};

/// @brief 观看历史项：视频 + 播放进度（断点续播/历史页进度条）。
struct WatchHistoryItem {
    Video video;
    std::int64_t progress_ms = 0;
    std::int64_t duration_ms = 0;
    std::int64_t updated_at = 0;
};


/// @brief 私信（direct_messages）。
struct DirectMessage {
    std::int64_t id = 0;
    std::int64_t from_user_id = 0;
    std::int64_t to_user_id = 0;
    std::string from_nickname;
    std::string to_nickname;
    std::string content;
    bool is_read = false;
    std::int64_t created_at = 0;
};

/// @brief 会话摘要（对方 + 最后一条 + 未读数）。
struct Conversation {
    std::int64_t user_id = 0;
    std::string nickname;
    std::string avatar_path;
    std::string last_message;
    std::int64_t last_at = 0;
    std::int64_t unread = 0;
};


/// @brief 直播场次（live_sessions）。
struct LiveSession {
    std::int64_t id = 0;
    std::int64_t host_id = 0;
    std::string host_nickname;
    std::string host_avatar;
    std::string title;
    std::string status;  ///< live / ended
    std::int64_t started_at = 0;
    std::int64_t ended_at = 0;
    std::int64_t viewer_count = 0;
    std::int64_t message_count = 0;
    /// @brief H1 心跳：主播房间页最近一次心跳（秒级时间戳）；0 = 历史行。
    std::int64_t last_heartbeat = 0;
    /// @brief G1 回放：结束直播后生成的 videos.id；0 = 无回放。
    std::int64_t replay_video_id = 0;
};

/// @brief 直播弹幕（live_messages）。
struct LiveMessage {
    std::int64_t id = 0;
    std::int64_t session_id = 0;
    std::int64_t user_id = 0;
    std::string nickname;
    std::string content;
    std::int64_t created_at = 0;
};

/// @brief 视频弹幕（danmaku，H45）：time_ms 为视频内时间点（毫秒）。
struct Danmaku {
    std::int64_t id = 0;
    std::int64_t video_id = 0;
    std::int64_t user_id = 0;
    std::string nickname;
    std::string content;
    std::int64_t time_ms = 0;
    std::string color = "#ffffff";
    std::int64_t created_at = 0;
};

/// @brief 视频合集（H48）：一个用户的有序视频列表。
/// @note cover 为空时由 List/Get 的 SQL 回退「第一个视频封面」；video_count 只数
///       已发布视频，保证列表计数与详情网格条数一致。
struct Collection {
    std::int64_t id = 0;
    std::int64_t user_id = 0;
    std::string title;
    std::string description;
    std::string cover;
    std::int64_t video_count = 0;
    std::int64_t created_at = 0;
    std::int64_t updated_at = 0;
};

/// @brief 直播观众（live_viewers JOIN users；只含 60s 活跃窗口内的行）。
struct LiveViewer {
    std::int64_t user_id = 0;
    std::string nickname;
    std::string avatar;
    std::int64_t last_seen = 0;
};

/// @brief 免打扰设置（只存储；推送通道待接，见 README）。
struct NotificationSettings {
    std::int64_t user_id = 0;
    bool dnd_enabled = false;
    std::string dnd_start = "22:00";
    std::string dnd_end = "08:00";
    std::int64_t updated_at = 0;
};

/// @brief 人审队列项（视频/评论统一）。
struct ReviewItem {
    std::int64_t id = 0;
    std::int64_t target_id = 0;
    std::int64_t author_id = 0;
    std::string target_type;
    std::string status;
    std::string reason;
    std::string target_title;
    std::string target_content;
    std::string author_nickname;
    std::int64_t created_at = 0;
    std::int64_t reviewed_at = 0;
};

/// @brief 举报单（9.3）。
struct Report {
    std::int64_t id = 0;
    std::int64_t reporter_id = 0;
    std::int64_t target_id = 0;
    std::int64_t handled_by = 0;
    std::int64_t created_at = 0;
    std::int64_t handled_at = 0;
    std::int64_t due_at = 0;
    std::string reporter_nickname;
    std::string target_type;
    std::string reason;
    std::string detail;
    std::string status;
    std::string handle_note;
};

/// @brief 青少年模式（简单版：只存储 + 内容过滤占位）。
struct TeenModeSettings {
    std::int64_t user_id = 0;
    bool enabled = false;
    int daily_limit_minutes = 40;
    std::int64_t updated_at = 0;
};

/// @brief 回收站记录（软删前状态 + 过期时间）。
struct VideoDeletionInfo {
    bool deleted = false;
    std::string prev_status;
    std::int64_t deleted_at = 0;
    std::int64_t purge_at = 0;
};


/// @brief 上传/草稿入库参数（一次事务写 videos + tags + video_tags + video_uploads）。
struct NewVideo {
    std::int64_t author_id = 0;
    std::string title;
    std::string description;
    std::string video_path;
    std::string cover_path;
    std::int64_t duration_ms = 5000;
    /// @brief 留空时 CreateVideo 按 duration_ms 推导（≤60 s = short，其余 long）。
    std::string kind;
    int width = 640;
    int height = 360;
    std::string audio_codec = "aac";
    bool has_audio = true;
    std::string status = "draft";
    std::string transcode_status = "pending";
    std::string original_path;
    std::vector<std::string> tags;
};

/// @brief video_uploads 表的转码状态（S6.3 队列 worker 与 status 路由共用）。
struct VideoTranscodeInfo {
    bool found = false;
    std::int64_t video_id = 0;
    std::string original_path;
    std::string transcode_status = "pending";
    std::string transcode_error;
};

class Dao final {
public:
    explicit Dao(Database& db) : m_db(db) {}

    std::optional<User> FindUserByUsername(std::string_view username);
    std::optional<User> GetUser(std::int64_t id);
    std::vector<User> ListUsers(int limit, int offset);

    std::vector<Tag> ListTags(int limit);

    /// @brief 按 id 倒序分页；before_id<=0 表示第一页。
    std::vector<Video> ListVideos(int limit, std::int64_t before_id);
    /// @brief Feed：published 视频按 created_at 倒序，id 作游标。
    /// @param viewer_id 当前登录用户（0=匿名）；>0 时双向过滤 user_blocks
    ///        （我拉黑的作者 + 拉黑我的作者），供 feed/search 列表使用。
    std::vector<Video> ListFeed(int limit, std::int64_t before_id,
                                std::int64_t viewer_id = 0);
    /// @brief 关注 Tab：我关注的人（按关注时间倒序），供 handlers 过滤作者。
    std::vector<std::int64_t> ListFollowingIds(std::int64_t follower_id);
    std::optional<Video> GetVideo(std::int64_t id);
    /// @brief H56 P1-3：按查看者取视频；owner 可见自己的 private。
    /// @details 与 GetVideo 的差别仅一处：viewer 是视频作者时不再排除
    ///          visibility='private'。他人/游客的 private 仍返回 nullopt；
    ///          taken_down 对所有人仍不可见（仅 admin 后台列表可见）；
    ///          status 不过滤（deleted 由 handler 显式判定，便于给出明确文案）。
    /// @param viewer_id 查看者（0=游客）。
    std::optional<Video> GetVideoForViewer(std::int64_t id,
                                           std::int64_t viewer_id);
    /// @brief 详情可见性（7.5）：found=false 表示视频不存在或已下架。
    struct VideoVisibility {
        bool found = false;
        std::int64_t author_id = 0;
        std::string visibility = "public";
    };
    VideoVisibility GetVideoVisibility(std::int64_t video_id);
    /// @param viewer_id 非 0 时回填每条评论的 liked（评论点赞，2026-11-30）。
    std::vector<Comment> ListComments(std::int64_t video_id, int limit,
                                      std::int64_t viewer_id = 0);

    /// @brief 幂等点赞：已存在返回 true 且不重复计数。
    /// @param created 可选出参：本次是否真的新增点赞（用于只通知一次作者）。
    bool AddLike(std::int64_t user_id, std::int64_t video_id, bool* created = nullptr);
    /// @brief 幂等取消点赞：不存在返回 true 且不重复减计数（BUG-1）。
    bool RemoveLike(std::int64_t user_id, std::int64_t video_id);
    /// @brief 当前用户是否已点赞（详情页回显按钮状态，BUG-1）。
    bool IsLiked(std::int64_t user_id, std::int64_t video_id);
    /// @brief 幂等关注。
    /// @param created 可选出参：本次是否真的新增关注（用于只通知被关注者一次）。
    bool AddFollow(std::int64_t follower_id, std::int64_t followee_id,
                   bool* created = nullptr);
    /// @brief 取消关注（BUG-2）：幂等，未关注时 removed=false 且返回 true。
    bool RemoveFollow(std::int64_t follower_id, std::int64_t followee_id,
                      bool* removed = nullptr);

    /// @brief 用户主页聚合计数（作品数/获赞/粉丝/关注）。
    UserStats GetUserStats(std::int64_t user_id);
    /// @brief 创作者数据中心（H46）：已发布作品汇总 / 最近 days 天趋势 / 播放 Top5。
    CreatorStats GetCreatorStats(std::int64_t user_id, int days = 7);
    /// @brief 通知列表（created_at 倒序，id 游标）+ 未读数。
    NotificationPage ListNotifications(std::int64_t user_id, int limit,
                                        std::int64_t before_id);
    Counts Stats();

    // ---- 本轮（C）：账号安全 / 隐私 / 运营 ----
    // 新增列（users.deleted_at/last_login_at/last_login_ip/likes_visible/
    // default_visibility/is_admin、videos.visibility/pinned_at/taken_down）与
    // audit_logs/analytics_events 两张表由 EnsureAccountSchema() 幂等补齐；
    // 不改 store/schema.sql（多 agent 共用，避免冲突）。

    /// @brief 幂等补齐本轮所需的列/表（启动时调用一次）。
    bool EnsureAccountSchema(std::string* error);
    /// @brief H47：幂等扩展 notifications.type 的 CHECK，允许 `mention`。
    /// @note schema.sql 只读（多 agent 共用），SQLite 又无法 ALTER CHECK，
    ///       故仅在检测到旧表定义时重建一次；新库由 schema.sql 先建、本方法兜底。
    bool EnsureMentionSchema(std::string* error);

    // 直播 MVP（L1）
    bool EnsureLiveSchema(std::string* error);
    /// @brief L6：幂等补齐 hidden_live_messages（下架弹幕隐藏表）。
    /// @note schema.sql 已含该表；此方法兜住「旧 schema 文件 + 旧库」的启动/查询路径。
    bool EnsureLiveHideSchema(std::string* error);
    /// @brief 开播：同主播已有 live 时复用该房间（不再新建第二场）。
    /// @note 新建行写入 last_heartbeat = now，避免刚开播就被惰性清理。
    std::optional<LiveSession> CreateLiveSession(std::int64_t host_id,
                                                 const std::string& title,
                                                 std::string* error);
    bool EndLiveSession(std::int64_t session_id, std::int64_t host_id,
                        std::string* error);
    /// @brief H1 主播心跳：仅本场主播且在直播中时可刷新 last_heartbeat。
    bool HeartbeatLiveSession(std::int64_t session_id, std::int64_t host_id,
                              std::string* error);
    /// @brief H1 惰性清理：把「live 但最后心跳（缺省用 started_at）超过
    ///        stale_seconds」的场次标记为 ended；返回被结束的行数。
    /// @note 阈值 100 分钟（6000s）：只有主播点「结束直播」或长时间无任何动静
    ///       才结束；刷新/关页/断网不能结束直播（用户明确要求）。
    /// @note 查询直播列表/详情/开播前调用，保证僵尸房不会一直占着直播 tab。
    std::int64_t SweepStaleLiveSessions(int stale_seconds = 6000);
    /// @brief G1：记录某场直播生成的回放视频（幂等，重复调用保留首次映射）。
    bool LinkLiveReplay(std::int64_t session_id, std::int64_t video_id,
                        std::string* error);
    /// @brief G1：查询某场直播的回放视频 id；无回放返回 0。
    std::int64_t GetLiveReplayVideoId(std::int64_t session_id);
    std::vector<LiveSession> ListLiveRooms(int limit);
    std::optional<LiveSession> GetLiveSession(std::int64_t session_id);
    std::vector<LiveMessage> ListLiveMessages(std::int64_t session_id,
                                              std::int64_t after_id, int limit);
    // ---- 视频弹幕（H45） ----
    /// @brief 幂等补齐 danmaku 表（schema.sql 已含；旧库/旧 schema 文件兜底）。
    bool EnsureDanmakuSchema(std::string* error);
    /// @brief 按 id 增量拉取视频弹幕（id > after_id，升序，最多 limit 条）。
    std::vector<Danmaku> ListDanmaku(std::int64_t video_id, std::int64_t after_id,
                                     int limit);
    /// @brief 写一条视频弹幕并回读（含昵称）；视频不存在时 error="video_not_found"。
    std::optional<Danmaku> AddDanmaku(std::int64_t video_id, std::int64_t user_id,
                                      std::string_view content,
                                      std::int64_t time_ms,
                                      std::string_view color, std::string* error);    /// @brief 下架隐藏一条弹幕（幂等 INSERT OR IGNORE）；只影响展示，不物理删除。
    /// @param hidden 出参：写入后该弹幕是否处于隐藏状态。
    bool HideLiveMessage(std::int64_t message_id, std::int64_t admin_id,
                         std::string_view reason, bool* hidden, std::string* error);
    /// @brief 弹幕是否已被下架隐藏（审核回执 hidden 字段 / 验证脚本断言）。
    bool IsLiveMessageHidden(std::int64_t message_id);
    std::optional<LiveMessage> SendLiveMessage(std::int64_t session_id,
                                               std::int64_t user_id,
                                               const std::string& content,
                                               std::string* error);
    /// @brief 观众心跳（L2）：upsert last_seen；房间不存在/已结束写 error 并返回 false。
    bool JoinLiveViewer(std::int64_t session_id, std::int64_t user_id,
                        std::string* error);

    /// @brief 最近 window_seconds 秒内活跃观众（按 last_seen 倒序，最多 limit 个）。
    std::vector<LiveViewer> ListLiveViewers(std::int64_t session_id,
                                            int window_seconds, int limit);


    /// @brief 上次登录快照（1.4 异常登录提示用）。
    struct LoginMeta {
        std::int64_t last_login_at = 0;
        std::string last_login_ip;
    };
    bool GetLoginMeta(std::int64_t user_id, LoginMeta* meta);
    bool TouchLogin(std::int64_t user_id, std::string_view ip);
    bool UpdatePassword(std::int64_t user_id, std::string_view password_hash);
    /// @brief 软删除：status='deleted' + deleted_at=now（30 天冷静期由接口层展示）。
    bool SoftDeleteUser(std::int64_t user_id);
    bool IsAdmin(std::int64_t user_id);

    /// @brief 用户隐私设置（7.3 喜欢 Tab 可见性；7.5 新作品默认可见性）。
    struct PrivacySettings {
        bool likes_visible = true;
        std::string default_visibility = "public";
    };
    bool GetPrivacy(std::int64_t user_id, PrivacySettings* out);
    bool SetLikesVisible(std::int64_t user_id, bool visible);
    bool SetDefaultVisibility(std::int64_t user_id, std::string_view visibility);

    /// @brief 置顶/取消置顶（7.2）；已置顶 3 个时 error="pin_limit"。
    bool SetVideoPinned(std::int64_t video_id, std::int64_t author_id, bool pinned,
                        std::string* error);
    /// @brief 设置三档可见性（7.5）；visibility ∈ public/followers/private。
    bool SetVideoVisibility(std::int64_t video_id, std::int64_t author_id,
                            std::string_view visibility, std::string* error);

    /// @brief 主页作品行：视频 + 置顶标记 + 可见性（前端画「置顶」角标）。
    struct UserVideoRow {
        Video video;
        bool pinned = false;
        std::string visibility = "public";
    };
    /// @brief 主页作品（置顶优先）；非本人按 7.5 过滤可见性。
    std::vector<UserVideoRow> ListUserVideos(std::int64_t author_id,
                                             std::int64_t viewer_id, bool is_self,
                                             int limit);
    /// @brief 喜欢 Tab（7.3）：调用方需先校验 likes_visible。
    std::vector<Video> ListUserLikes(std::int64_t user_id, int limit);

    /// @brief 粉丝列表 / 关注列表（7.4），follows.id 游标倒序。
    std::vector<User> ListFollowers(std::int64_t user_id, int limit,
                                    std::int64_t before_id);
    std::vector<User> ListFollowing(std::int64_t user_id, int limit,
                                    std::int64_t before_id);
    bool RemoveFollower(std::int64_t owner_id, std::int64_t follower_id, bool* removed);
    bool IsFollowing(std::int64_t follower_id, std::int64_t followee_id);

    // ---- 运营（10.1–10.5） ----

    /// @brief 后台用户列表行（含作品数/粉丝数）。
    struct AdminUserRow {
        User user;
        std::int64_t video_count = 0;
        std::int64_t follower_count = 0;
    };
    /// @brief 后台视频列表行（含下架/可见性）。
    struct AdminVideoRow {
        Video video;
        bool taken_down = false;
        std::string visibility = "public";
    };
    /// @brief 审计日志行（who/when/what，10.5）。
    struct AuditLog {
        std::int64_t id = 0;
        std::int64_t actor_id = 0;
        std::string actor_name;
        std::string action;
        std::string target_type;
        std::int64_t target_id = 0;
        std::string detail;
        std::int64_t created_at = 0;
    };
    /// @brief 运营统计（10.2）：全部由 SQL 聚合，不依赖外部报表服务。
    struct AdminStats {
        std::int64_t users_total = 0;
        std::int64_t users_active = 0;
        std::int64_t users_banned = 0;
        std::int64_t users_deleted = 0;
        std::int64_t videos_total = 0;
        std::int64_t videos_published = 0;
        std::int64_t videos_taken_down = 0;
        std::int64_t plays = 0;
        std::int64_t play_events = 0;
        std::int64_t likes = 0;
        std::int64_t comments = 0;
        std::int64_t favorites = 0;
        std::int64_t interactions = 0;
        std::int64_t dau = 0;
        std::int64_t new_users_today = 0;
        std::int64_t events_total = 0;
        double interaction_rate = 0.0;
        double retention_d1 = 0.0;
    };
    struct DailyStat {
        std::string date;
        std::int64_t dau = 0;
        std::int64_t plays = 0;
        std::int64_t interactions = 0;
    };

    bool SetUserStatus(std::int64_t user_id, std::string_view status, std::string* error);
    bool SetVideoTakenDown(std::int64_t video_id, bool down, std::string* error);
    std::vector<AdminUserRow> ListUsersForAdmin(int limit, int offset,
                                                std::string_view query,
                                                std::int64_t* total);
    std::vector<AdminVideoRow> ListVideosForAdmin(int limit, int offset,
                                                  std::string_view filter,
                                                  std::int64_t* total);
    AdminStats GetAdminStats();
    std::vector<DailyStat> GetDailyStats(int days);

    bool AddAuditLog(std::int64_t actor_id, std::string_view action,
                     std::string_view target_type, std::int64_t target_id,
                     std::string_view detail);
    std::vector<AuditLog> ListAuditLogs(int limit, int offset, std::int64_t* total);

    /// @brief 写一条埋点（10.3）；user_id=0 表示匿名。
    bool AddEvent(std::int64_t user_id, std::string_view event_name,
                  std::string_view target, std::int64_t ts);
    /// @brief F2：有效播放计数原子 +1，返回累加后的 play_count；0 表示失败。
    std::int64_t IncrementPlayCount(std::int64_t video_id);

    // ---- 账号（S9） ----
    /// @brief 按登录名（用户名/手机号/邮箱）查用户 + 密码哈希。
    bool GetAccount(std::string_view account, User* user, std::string* password_hash);
    /// @brief 创建用户；返回新 id（0 = 失败，error 写原因）。
    std::int64_t CreateUser(std::string_view username, std::string_view nickname,
                            std::string_view password_hash, std::string* error);
    /// @brief 昵称是否已被其他用户占用。
    bool NicknameExists(std::string_view nickname, std::int64_t exclude_user_id);
    /// @brief 更新昵称/头像/简介（空串表示不修改）；失败写 error。
    bool UpdateProfile(std::int64_t user_id, std::string_view nickname,
                       std::string_view avatar_path, std::string_view bio,
                       std::string* error);

    // ---- 上传/发布（S4.2） ----
    std::optional<std::int64_t> FindIdempotentVideo(std::string_view scope,
                                                    std::string_view key,
                                                    std::int64_t user_id);
    bool SaveIdempotent(std::string_view scope, std::string_view key,
                        std::int64_t user_id, std::int64_t video_id);
    /// @brief 事务创建视频（含标签与转码状态）；失败返回 nullopt。
    std::optional<Video> CreateVideo(const NewVideo& input, std::string* error);
    /// @brief 发布：仅作者本人、且当前状态为 draft/reviewing；成功后写审核通知。
    std::optional<Video> PublishVideo(std::int64_t video_id, std::int64_t author_id,
                                      std::string* error);
    bool VideoExists(std::int64_t video_id);

    // ---- 转码状态（S6.3 异步队列） ----
    /// @brief 读 video_uploads 的转码状态；不存在时 found=false。
    VideoTranscodeInfo GetVideoTranscode(std::int64_t video_id);
    /// @brief 只更新转码状态/错误（队列 worker 用）；失败返回 false。
    bool UpdateVideoTranscode(std::int64_t video_id, std::string_view status,
                              std::string_view error);
    /// @brief 转码成功：更新 videos 的路径/时长/分辨率/音轨，并标记 done。
    bool ApplyTranscodedMedia(std::int64_t video_id, std::string_view video_path,
                              std::string_view cover_path, std::int64_t duration_ms,
                              int width, int height, bool has_audio,
                              std::string_view audio_codec);

    // ---- 评论（S4.1） ----
    /// @brief 新增评论/回复；校验视频与父评论；计数 + 通知作者。
    std::optional<Comment> AddComment(std::int64_t video_id, std::int64_t user_id,
                                      std::int64_t parent_id, std::string_view content,
                                      std::string* error);
    /// @brief 60 秒内同用户同视频同内容的评论（幂等去重）。
    std::optional<Comment> FindRecentComment(std::int64_t video_id, std::int64_t user_id,
                                             std::string_view content, int within_seconds);

    // ---- 收藏（S4.1） ----
    bool AddFavorite(std::int64_t user_id, std::int64_t video_id, bool* created,
                     std::string* error);
    bool RemoveFavorite(std::int64_t user_id, std::int64_t video_id, bool* removed,
                        std::string* error);
    bool IsFavorited(std::int64_t user_id, std::int64_t video_id);
    std::vector<Video> ListFavorites(std::int64_t user_id, int limit,
                                     std::int64_t before_id);

    // ---- 视频合集（H48）----
    /// @brief 幂等补齐 collections / collection_videos（schema.sql 已含，旧库兜底）。
    bool EnsureCollectionsSchema(std::string* error);
    /// @brief 某人的合集列表（created_at 倒序），含 video_count 与回退后的封面。
    /// @param viewer_id 查看者（0=游客）；video_count/cover 只统计该查看者可见的视频。
    std::vector<Collection> ListCollections(std::int64_t user_id,
                                            std::int64_t viewer_id);
    /// @param viewer_id 查看者（0=游客）；与 ListCollections 同口径。
    std::optional<Collection> GetCollection(std::int64_t collection_id,
                                            std::int64_t viewer_id);
    /// @brief 新建合集（标题/描述由 handler 校验长度与敏感词）。
    std::optional<Collection> CreateCollection(std::int64_t user_id,
                                               std::string_view title,
                                               std::string_view description,
                                               std::string* error);
    /// @brief 追加视频到合集末尾；已存在时 added=false（幂等，不重复）。
    /// @param viewer_id 合集 owner；加入前按该视角校验视频可见性（H56 P2-1）。
    /// @param error collection_not_found / video_not_found / SQL 错误。
    bool AddCollectionVideo(std::int64_t collection_id, std::int64_t video_id,
                            std::int64_t viewer_id, bool* added,
                            std::string* error);
    /// @brief 从合集移除视频（幂等）；同步刷新 collections.updated_at。
    bool RemoveCollectionVideo(std::int64_t collection_id,
                               std::int64_t video_id, bool* removed,
                               std::string* error);
    /// @brief 合集内视频（按 position 升序，只含该查看者可见的视频）。
    std::vector<Video> ListCollectionVideos(std::int64_t collection_id,
                                            std::int64_t viewer_id);
    /// @brief H49：删除合集（仅 owner）；同一事务内先清成员再删本体。
    /// @param error collection_not_found / forbidden / SQL 错误。
    bool DeleteCollection(std::int64_t collection_id, std::int64_t user_id,
                          bool* deleted, std::string* error);

    // ---- 通知已读 ----
    bool MarkNotificationRead(std::int64_t notification_id, std::int64_t user_id);
    int MarkAllNotificationsRead(std::int64_t user_id);
    std::int64_t UnreadNotifications(std::int64_t user_id);

    /// @brief 写一条通知（评论/收藏/审核用）；失败返回 false。
    /// @details P2-8：按业务去重键合并，重复互动不再刷屏——
    ///  - 视频审核（type=review 且 video_id>0）：同一作者 + 同一视频只保留一条，
    ///    合并时刷新正文/时间并把未读重新点亮（发布与管理员审核两条路径都可能触发）；
    ///  - 点赞/评论/回复/关注/收藏：同一接收者 + type + 触发者 + 视频只保留一条；
    ///  - system（举报回执）与评论审核（video_id=0）不合并，每条结果都要留痕。
    bool AddNotification(std::int64_t user_id, std::string_view type,
                         std::int64_t actor_id, std::int64_t video_id,
                         std::string_view content);

    // ---- H49：弹幕 @ 提及（复用 H47 的 mention 通道）----
    /// @brief 幂等补 notifications.danmaku_id 列（schema.sql 只读，运行时 ALTER）。
    bool EnsureDanmakuMentionSchema(std::string* error);
    /// @brief 写一条弹幕 @ 通知；每条弹幕独立留痕（不走 300s 互动合并）。
    /// @param danmaku_id 被 @ 的那条弹幕 id（payload 字段），必须 > 0。
    bool AddDanmakuMentionNotification(std::int64_t user_id,
                                       std::int64_t actor_id,
                                       std::int64_t video_id,
                                       std::int64_t danmaku_id,
                                       std::string_view content);
    /// @brief 取通知关联的弹幕 id；评论 @ / 其它通知返回 0。
    std::int64_t NotificationDanmakuId(std::int64_t notification_id);

    // ---- 社交扩展（本轮：2.6 编辑/删除、6.3–6.5 消息、9.2–9.5 安全） ----
    /// @brief 幂等创建社交扩展表（messages/blocks/reports/review/...）。
    bool EnsureSocialSchema();

    // 2.6 编辑/删除/回收站
    bool UpdateVideoMeta(std::int64_t video_id, std::int64_t author_id,
                         std::string_view title,
                         const std::vector<std::string>& tags,
                         std::string* error);
    bool SoftDeleteVideo(std::int64_t video_id, std::int64_t author_id,
                         std::string* prev_status, std::string* error);
    bool RestoreVideo(std::int64_t video_id, std::int64_t author_id,
                      std::string* error);
    VideoDeletionInfo GetVideoDeletion(std::int64_t video_id);
    std::vector<Video> ListRecycleBin(std::int64_t author_id, int limit);

    /// @brief H40 草稿箱行：视频 + 转码状态/失败原因。
    struct DraftVideoRow {
        Video video;
        std::string transcode_status = "pending";
        std::string transcode_error;
    };
    /// @brief 本人未发布且未删除的视频（draft/reviewing/rejected），按创建时间倒序。
    std::vector<DraftVideoRow> ListDrafts(std::int64_t author_id, int limit);

    // 6.3 私信
    std::optional<DirectMessage> SendMessage(std::int64_t from_user_id,
                                             std::int64_t to_user_id,
                                             std::string_view content,
                                             std::string* error);
    std::vector<Conversation> ListConversations(std::int64_t user_id, int limit);
    std::vector<DirectMessage> ListMessages(std::int64_t user_id,
                                            std::int64_t peer_id, int limit,
                                            std::int64_t before_id, bool mark_read);
    std::int64_t UnreadMessages(std::int64_t user_id);

    // 6.4 免打扰
    NotificationSettings GetNotificationSettings(std::int64_t user_id);
    bool SaveNotificationSettings(std::int64_t user_id, bool enabled,
                                  std::string_view start, std::string_view end,
                                  std::string* error);

    // 9.2 人审
    int SyncReviewQueue();
    std::vector<ReviewItem> ListReviewQueue(std::string_view status, int limit);
    std::optional<ReviewItem> GetReviewItem(std::int64_t review_id);
    bool ReviewAction(std::int64_t review_id, std::int64_t admin_id, bool approve,
                      std::string_view reason, std::string* error);
    bool AddReviewItem(std::string_view target_type, std::int64_t target_id,
                       std::string_view reason);
    bool HideComment(std::int64_t comment_id, std::string_view reason);
    bool IsCommentHidden(std::int64_t comment_id);

    // 9.3 举报
    std::optional<Report> CreateReport(std::int64_t reporter_id,
                                       std::string_view target_type,
                                       std::int64_t target_id,
                                       std::string_view reason,
                                       std::string_view detail,
                                       std::string* error);
    std::optional<Report> GetReport(std::int64_t report_id);
    std::vector<Report> ListReports(std::string_view status, int limit);
    bool HandleReport(std::int64_t report_id, std::int64_t admin_id,
                      std::string_view action, std::string_view note,
                      std::string* error);

    // 9.4 拉黑
    bool BlockUser(std::int64_t user_id, std::int64_t target_id, bool* created,
                   std::string* error);
    bool UnblockUser(std::int64_t user_id, std::int64_t target_id, bool* removed);
    bool IsBlocked(std::int64_t user_a, std::int64_t user_b);
    std::vector<User> ListBlockedUsers(std::int64_t user_id);

    // 9.5 青少年模式
    TeenModeSettings GetTeenMode(std::int64_t user_id);
    bool SaveTeenMode(std::int64_t user_id, bool enabled, int daily_limit_minutes,
                      std::string* error);

    // ---- 10. 观看历史 / 稍后再看 / 评论点赞（2026-11-30 功能扩展） ----
    // watch_history / watch_later / comment_likes 三张表由 EnsureEngageSchema()
    // 懒建，不改 store/schema.sql（与并行 agent 解耦）。
    bool EnsureEngageSchema();
    bool UpsertWatchProgress(std::int64_t user_id, std::int64_t video_id,
                             std::int64_t progress_ms, std::int64_t duration_ms);
    std::vector<WatchHistoryItem> ListWatchHistory(std::int64_t user_id, int limit);
    std::optional<WatchHistoryItem> GetWatchProgress(std::int64_t user_id,
                                                     std::int64_t video_id);
    int ClearWatchHistory(std::int64_t user_id);
    bool DeleteWatchHistory(std::int64_t user_id, std::int64_t video_id);
    bool AddWatchLater(std::int64_t user_id, std::int64_t video_id, bool* created,
                       std::string* error);
    bool RemoveWatchLater(std::int64_t user_id, std::int64_t video_id, bool* removed,
                          std::string* error);
    bool IsWatchLater(std::int64_t user_id, std::int64_t video_id);
    std::vector<Video> ListWatchLater(std::int64_t user_id, int limit);
    bool AddCommentLike(std::int64_t user_id, std::int64_t comment_id, bool* created,
                        std::int64_t* like_count, std::string* error);
    bool RemoveCommentLike(std::int64_t user_id, std::int64_t comment_id, bool* removed,
                           std::int64_t* like_count, std::string* error);

    const std::string& LastError() const { return m_last_error; }

private:
    std::vector<std::string> LoadTags(std::int64_t video_id);
    std::optional<Comment> GetComment(std::int64_t comment_id);

    Database& m_db;
    std::string m_last_error;
};

}  // namespace douyin
