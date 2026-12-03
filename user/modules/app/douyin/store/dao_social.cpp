// Go2Cpp 抖音 —— 本轮新增 DAO 实现（账号/上传/评论/收藏/通知已读）。
//
// 与 store/dao.cpp 的只读查询分离：
//   * 写路径全部走显式事务（storage::Transaction），失败 Rollback；
//   * 计数更新与明细写入在同一事务，避免「评论成功但计数没加」；
//   * 幂等：收藏 INSERT OR IGNORE、评论 60 s 去重、上传幂等键表；
//   * SQL 全部参数化，禁止拼接用户输入（S9.3）。
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "go2cpp/sync.hpp"
#include "store/dao.h"

namespace douyin {

namespace storage = go2cpp::storage;

namespace {

constexpr const char* kVideoColumns =
    "v.id, v.author_id, u.nickname, v.title, v.description, v.video_path, "
    "v.cover_path, v.duration_ms, v.width, v.height, v.audio_codec, v.has_audio, "
    "v.status, v.like_count, v.comment_count, v.favorite_count, v.share_count, "
    "v.play_count, v.created_at, v.kind";

User ReadUser(const storage::Rows& row) {
    User user;
    user.id = row.Int64(0);
    user.username = row.Text(1);
    user.nickname = row.Text(2);
    user.avatar_path = row.Text(3);
    user.bio = row.Text(4);
    user.created_at = row.Int64(5);
    user.status = row.Text(6);
    return user;
}

Video ReadVideo(const storage::Rows& row) {
    Video video;
    video.id = row.Int64(0);
    video.author_id = row.Int64(1);
    video.author_nickname = row.Text(2);
    video.title = row.Text(3);
    video.description = row.Text(4);
    video.video_path = row.Text(5);
    video.cover_path = row.Text(6);
    video.duration_ms = row.Int64(7);
    video.width = static_cast<int>(row.Int64(8));
    video.height = static_cast<int>(row.Int64(9));
    video.audio_codec = row.Text(10);
    video.has_audio = row.Int64(11) != 0;
    video.status = row.Text(12);
    video.like_count = row.Int64(13);
    video.comment_count = row.Int64(14);
    video.favorite_count = row.Int64(15);
    video.share_count = row.Int64(16);
    video.play_count = row.Int64(17);
    video.created_at = row.Int64(18);
    video.kind = row.Text(19);
    if (video.kind.empty()) {
        video.kind = VideoKindForDuration(video.duration_ms);
    }
    return video;
}

Comment ReadComment(const storage::Rows& row) {
    Comment comment;
    comment.id = row.Int64(0);
    comment.video_id = row.Int64(1);
    comment.user_id = row.Int64(2);
    comment.user_nickname = row.Text(3);
    comment.parent_id = row.Int64(4);
    comment.content = row.Text(5);
    comment.like_count = row.Int64(6);
    comment.created_at = row.Int64(7);
    comment.parent_user = row.Text(8);
    comment.parent_content_preview = row.Text(9);
    return comment;
}

}  // namespace

bool Dao::GetAccount(std::string_view account, User* user, std::string* password_hash) {
    auto result = m_db.raw()->Query(
        "SELECT id, username, nickname, avatar_path, bio, created_at, status, "
        "password_hash FROM users WHERE username = ?",
        std::string(account));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return false;
    }
    if (user != nullptr) {
        *user = ReadUser(rows);
    }
    if (password_hash != nullptr) {
        *password_hash = rows.Text(7);
    }
    return true;
}

std::int64_t Dao::CreateUser(std::string_view username, std::string_view nickname,
                             std::string_view password_hash, std::string* error) {
    auto result = m_db.raw()->Exec(
        "INSERT INTO users(username, nickname, password_hash, avatar_path, bio, "
        "created_at, status) VALUES(?, ?, ?, '', '', strftime('%s','now'), 'active')",
        std::string(username), std::string(nickname), std::string(password_hash));
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return 0;
    }
    const std::int64_t id = m_db.raw()->LastInsertRowId();
    if (id <= 0) {
        if (error != nullptr) {
            *error = "insert 未返回 rowid";
        }
        return 0;
    }
    return id;
}

bool Dao::NicknameExists(std::string_view nickname, std::int64_t exclude_user_id) {
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM users WHERE nickname = ? AND id <> ?",
        std::string(nickname), exclude_user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return true;  // 查询失败按「已占用」处理，避免重名写入。
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

bool Dao::UpdateProfile(std::int64_t user_id, std::string_view nickname,
                        std::string_view avatar_path, std::string_view bio,
                        std::string* error) {
    auto result = m_db.raw()->Exec(
        "UPDATE users SET nickname = ?, avatar_path = ?, bio = ? WHERE id = ?",
        std::string(nickname), std::string(avatar_path), std::string(bio), user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return result.Value().changes > 0;
}

std::optional<std::int64_t> Dao::FindIdempotentVideo(std::string_view scope,
                                                     std::string_view key,
                                                     std::int64_t user_id) {
    auto result = m_db.raw()->Query(
        "SELECT video_id FROM idempotency_keys WHERE scope = ? AND key = ? AND user_id = ?",
        std::string(scope), std::string(key), user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return rows.Int64(0);
}

bool Dao::SaveIdempotent(std::string_view scope, std::string_view key,
                         std::int64_t user_id, std::int64_t video_id) {
    auto result = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO idempotency_keys(scope, key, user_id, video_id, created_at) "
        "VALUES(?, ?, ?, ?, strftime('%s','now'))",
        std::string(scope), std::string(key), user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

std::optional<Video> Dao::CreateVideo(const NewVideo& input, std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<Video>{};
    };
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO videos(author_id, title, description, video_path, cover_path, "
        "duration_ms, width, height, video_codec, audio_codec, has_audio, status, "
        "kind, pinned_at, created_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, 'h264', ?, ?, "
        "?, ?, 0, strftime('%s','now'))",
        input.author_id, input.title, input.description, input.video_path,
        input.cover_path, input.duration_ms, static_cast<std::int64_t>(input.width),
        static_cast<std::int64_t>(input.height), input.audio_codec,
        input.has_audio ? 1 : 0, input.status,
        input.kind.empty() ? VideoKindForDuration(input.duration_ms) : input.kind);
    if (!inserted) {
        transaction.Rollback();
        return fail(inserted.Err().ToString());
    }
    const std::int64_t video_id = m_db.raw()->LastInsertRowId();
    if (video_id <= 0) {
        transaction.Rollback();
        return fail("insert 未返回视频 id");
    }
    for (const auto& tag : input.tags) {
        if (tag.empty()) {
            continue;
        }
        auto tag_insert = m_db.raw()->Exec(
            "INSERT INTO tags(name, video_count, created_at) "
            "VALUES(?, 0, strftime('%s','now')) ON CONFLICT(name) DO NOTHING",
            tag);
        if (!tag_insert) {
            transaction.Rollback();
            return fail(tag_insert.Err().ToString());
        }
        auto tag_query = m_db.raw()->Query("SELECT id FROM tags WHERE name = ?", tag);
        if (!tag_query) {
            transaction.Rollback();
            return fail(tag_query.Err().ToString());
        }
        auto tag_rows = std::move(tag_query).Value();
        if (!tag_rows.Next()) {
            transaction.Rollback();
            return fail("标签写入后查不到: " + tag);
        }
        const std::int64_t tag_id = tag_rows.Int64(0);
        auto link = m_db.raw()->Exec(
            "INSERT OR IGNORE INTO video_tags(video_id, tag_id) VALUES(?, ?)",
            video_id, tag_id);
        if (!link) {
            transaction.Rollback();
            return fail(link.Err().ToString());
        }
        auto recount = m_db.raw()->Exec(
            "UPDATE tags SET video_count = (SELECT COUNT(*) FROM video_tags "
            "WHERE tag_id = ?) WHERE id = ?",
            tag_id, tag_id);
        if (!recount) {
            transaction.Rollback();
            return fail(recount.Err().ToString());
        }
    }
    auto upload = m_db.raw()->Exec(
        "INSERT OR REPLACE INTO video_uploads(video_id, original_path, transcode_status, "
        "transcode_error, created_at) VALUES(?, ?, ?, '', strftime('%s','now'))",
        video_id, input.original_path.empty() ? input.video_path : input.original_path,
        input.transcode_status);
    if (!upload) {
        transaction.Rollback();
        return fail(upload.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return GetVideo(video_id);
}

std::optional<Video> Dao::PublishVideo(std::int64_t video_id, std::int64_t author_id,
                                       std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<Video>{};
    };
    auto current = m_db.raw()->Query(
        "SELECT author_id, status, title FROM videos WHERE id = ?", video_id);
    if (!current) {
        return fail(current.Err().ToString());
    }
    auto rows = std::move(current).Value();
    if (!rows.Next()) {
        return fail("video_not_found");
    }
    if (rows.Int64(0) != author_id) {
        return fail("forbidden");
    }
    const std::string status = rows.Text(1);
    const std::string title = rows.Text(2);
    if (status != "draft" && status != "reviewing") {
        return fail("invalid_state:" + status);
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE videos SET status = 'published' WHERE id = ? AND author_id = ?",
        video_id, author_id);
    if (!updated) {
        transaction.Rollback();
        return fail(updated.Err().ToString());
    }
    // P2-8：审核通过通知按「作者 + 视频」去重，并带上标题——不同视频的通知
    // 不再是一模一样的同一句话，同一视频也只保留一条。
    if (!AddNotification(author_id, "review", 0, video_id,
                         "你的视频《" + title + "》已通过审核并发布")) {
        transaction.Rollback();
        return fail(m_last_error);
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return GetVideo(video_id);
}

bool Dao::VideoExists(std::int64_t video_id) {
    auto result = m_db.raw()->Query("SELECT 1 FROM videos WHERE id = ?", video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

std::optional<Comment> Dao::GetComment(std::int64_t comment_id) {
    auto result = m_db.raw()->Query(
        "SELECT c.id, c.video_id, c.user_id, u.nickname, COALESCE(c.parent_id, 0), "
        "c.content, c.like_count, c.created_at, COALESCE(pu.nickname, ''), "
        "COALESCE(CASE WHEN length(p.content) > 20 THEN "
        "substr(p.content, 1, 20) || '…' ELSE p.content END, '') "
        "FROM comments c JOIN users u ON u.id = c.user_id "
        "LEFT JOIN comments p ON p.id = c.parent_id "
        "LEFT JOIN users pu ON pu.id = p.user_id WHERE c.id = ?",
        comment_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return ReadComment(rows);
}

std::optional<Comment> Dao::FindRecentComment(std::int64_t video_id, std::int64_t user_id,
                                              std::string_view content,
                                              int within_seconds) {
    auto result = m_db.raw()->Query(
        "SELECT id FROM comments WHERE video_id = ? AND user_id = ? AND content = ? "
        "AND created_at >= strftime('%s','now') - ? ORDER BY id DESC LIMIT 1",
        video_id, user_id, std::string(content),
        static_cast<std::int64_t>(within_seconds));
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return GetComment(rows.Int64(0));
}

std::optional<Comment> Dao::AddComment(std::int64_t video_id, std::int64_t user_id,
                                       std::int64_t parent_id, std::string_view content,
                                       std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<Comment>{};
    };
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto video = m_db.raw()->Query("SELECT author_id FROM videos WHERE id = ?", video_id);
    if (!video) {
        transaction.Rollback();
        return fail(video.Err().ToString());
    }
    auto video_rows = std::move(video).Value();
    if (!video_rows.Next()) {
        transaction.Rollback();
        return fail("video_not_found");
    }
    const std::int64_t author_id = video_rows.Int64(0);
    // BUG-3：回复通知的收件人是「被回复评论的作者」，不是视频作者/回复者。
    std::int64_t reply_to_user = 0;
    if (parent_id > 0) {
        auto parent = m_db.raw()->Query(
            "SELECT video_id, user_id FROM comments WHERE id = ?", parent_id);
        if (!parent) {
            transaction.Rollback();
            return fail(parent.Err().ToString());
        }
        auto parent_rows = std::move(parent).Value();
        if (!parent_rows.Next()) {
            transaction.Rollback();
            return fail("parent_comment_not_found");
        }
        if (parent_rows.Int64(0) != video_id) {
            transaction.Rollback();
            return fail("parent_comment_video_mismatch");
        }
        reply_to_user = parent_rows.Int64(1);
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO comments(video_id, user_id, parent_id, content, like_count, "
        "created_at) VALUES(?, ?, NULLIF(?, 0), ?, 0, strftime('%s','now'))",
        video_id, user_id, parent_id, std::string(content));
    if (!inserted) {
        transaction.Rollback();
        return fail(inserted.Err().ToString());
    }
    const std::int64_t comment_id = m_db.raw()->LastInsertRowId();
    auto counter = m_db.raw()->Exec(
        "UPDATE videos SET comment_count = comment_count + 1 WHERE id = ?", video_id);
    if (!counter) {
        transaction.Rollback();
        return fail(counter.Err().ToString());
    }
    std::string nickname;
    auto actor = m_db.raw()->Query("SELECT nickname FROM users WHERE id = ?", user_id);
    if (actor) {
        auto actor_rows = std::move(actor).Value();
        if (actor_rows.Next()) {
            nickname = actor_rows.Text(0);
        }
    }
    const std::int64_t recipient =
        parent_id > 0 ? reply_to_user : author_id;
    const char* type = parent_id > 0 ? "reply" : "comment";
    // 自己回复/评论自己的内容不再生成「自己通知自己」的脏通知。
    if (recipient > 0 && recipient != user_id) {
        if (!AddNotification(recipient, type, user_id, video_id,
                             nickname + (parent_id > 0 ? " 回复了你的评论"
                                                       : " 评论了你的视频"))) {
            transaction.Rollback();
            return fail(m_last_error);
        }
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return GetComment(comment_id);
}

bool Dao::AddFavorite(std::int64_t user_id, std::int64_t video_id, bool* created,
                      std::string* error) {
    if (created != nullptr) {
        *created = false;
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        m_last_error = begin.ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto video = m_db.raw()->Query("SELECT author_id FROM videos WHERE id = ?", video_id);
    if (!video) {
        transaction.Rollback();
        return false;
    }
    auto video_rows = std::move(video).Value();
    if (!video_rows.Next()) {
        transaction.Rollback();
        m_last_error = "video_not_found";
        return false;
    }
    const std::int64_t author_id = video_rows.Int64(0);
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO favorites(user_id, video_id, folder, created_at) "
        "VALUES(?, ?, '默认收藏夹', strftime('%s','now'))",
        user_id, video_id);
    if (!inserted) {
        transaction.Rollback();
        m_last_error = inserted.Err().ToString();
        return false;
    }
    const bool did_create = inserted.Value().changes > 0;
    if (did_create) {
        auto counter = m_db.raw()->Exec(
            "UPDATE videos SET favorite_count = MIN(favorite_count + 1, 100000) "
            "WHERE id = ?",
            video_id);
        if (!counter) {
            transaction.Rollback();
            m_last_error = counter.Err().ToString();
            return false;
        }
        if (author_id != user_id) {
            if (!AddNotification(author_id, "like", user_id, video_id,
                                 "收藏了你的视频")) {
                transaction.Rollback();
                return false;
            }
        }
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        return false;
    }
    if (created != nullptr) {
        *created = did_create;
    }
    return true;
}

bool Dao::RemoveFavorite(std::int64_t user_id, std::int64_t video_id, bool* removed,
                         std::string* error) {
    if (removed != nullptr) {
        *removed = false;
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        m_last_error = begin.ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto deleted = m_db.raw()->Exec(
        "DELETE FROM favorites WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!deleted) {
        transaction.Rollback();
        m_last_error = deleted.Err().ToString();
        return false;
    }
    const bool did_remove = deleted.Value().changes > 0;
    if (did_remove) {
        auto counter = m_db.raw()->Exec(
            "UPDATE videos SET favorite_count = MAX(favorite_count - 1, 0) WHERE id = ?",
            video_id);
        if (!counter) {
            transaction.Rollback();
            m_last_error = counter.Err().ToString();
            return false;
        }
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        return false;
    }
    if (removed != nullptr) {
        *removed = did_remove;
    }
    return true;
}

bool Dao::IsFavorited(std::int64_t user_id, std::int64_t video_id) {
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM favorites WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

std::vector<Video> Dao::ListFavorites(std::int64_t user_id, int limit,
                                      std::int64_t before_id) {
    std::vector<Video> videos;
    const std::string sql =
        std::string("SELECT ") + kVideoColumns +
        " FROM favorites f JOIN videos v ON v.id = f.video_id "
        "JOIN users u ON u.id = v.author_id WHERE f.user_id = ? AND v.status = 'published'" +
        (before_id > 0 ? " AND f.id < ?" : "") + " ORDER BY f.id DESC LIMIT ?";
    auto result = before_id > 0
                      ? m_db.raw()->Query(sql, user_id, before_id,
                                          static_cast<std::int64_t>(limit))
                      : m_db.raw()->Query(sql, user_id, static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Video video = ReadVideo(rows);
        video.tags = LoadTags(video.id);
        videos.push_back(std::move(video));
    }
    return videos;
}

bool Dao::MarkNotificationRead(std::int64_t notification_id, std::int64_t user_id) {
    auto result = m_db.raw()->Exec(
        "UPDATE notifications SET is_read = 1 WHERE id = ? AND user_id = ?",
        notification_id, user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return result.Value().changes > 0;
}

int Dao::MarkAllNotificationsRead(std::int64_t user_id) {
    auto result = m_db.raw()->Exec(
        "UPDATE notifications SET is_read = 1 WHERE user_id = ? AND is_read = 0", user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return -1;
    }
    return result.Value().changes;
}

std::int64_t Dao::UnreadNotifications(std::int64_t user_id) {
    auto result = m_db.raw()->Query(
        "SELECT COUNT(*) FROM notifications WHERE user_id = ? AND is_read = 0", user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return 0;
    }
    auto rows = std::move(result).Value();
    return rows.Next() ? rows.Int64(0) : 0;
}

bool Dao::AddNotification(std::int64_t user_id, std::string_view type,
                          std::int64_t actor_id, std::int64_t video_id,
                          std::string_view content) {
    if (user_id <= 0) {
        m_last_error = "invalid_notification_receiver";
        return false;
    }
    const std::string type_text(type);
    // P2-8 去重键 + F19 时间窗：
    //  - 视频审核：作者 + 视频（发布与管理员审核两条路径可能各写一条，合并成一条）；
    //  - 互动类（点赞/评论/回复/关注）：接收者 + type + 触发者 + 视频，
    //    只在 kInteractionDedupeWindowSec 内合并；超出窗口重新插入，
    //    否则同一人第二次互动会被永久吞掉（U28/F16 回归 r6）。
    //  - system 与评论审核（video_id=0）不去重，避免吞掉不同回执/不同评论的处理结果。
    constexpr std::int64_t kInteractionDedupeWindowSec = 300;
    const bool review_target = type_text == "review" && video_id > 0;
    const bool interaction = type_text != "review" && type_text != "system";
    std::int64_t existing_id = 0;
    if (review_target) {
        storage::Result<storage::Rows> existing = m_db.raw()->Query(
            "SELECT id FROM notifications WHERE user_id = ? AND type = 'review' "
            "AND IFNULL(video_id, 0) = ? ORDER BY id DESC LIMIT 1",
            user_id, video_id);
        if (!existing) {
            m_last_error = existing.Err().ToString();
            return false;
        }
        auto rows = std::move(existing).Value();
        if (rows.Next()) {
            existing_id = rows.Int64(0);
        }
    } else if (interaction) {
        storage::Result<storage::Rows> existing = m_db.raw()->Query(
            "SELECT id FROM notifications WHERE user_id = ? AND type = ? "
            "AND IFNULL(actor_id, 0) = ? AND IFNULL(video_id, 0) = ? "
            "AND created_at >= strftime('%s','now') - ? "
            "ORDER BY id DESC LIMIT 1",
            user_id, type_text, actor_id, video_id,
            kInteractionDedupeWindowSec);
        if (!existing) {
            m_last_error = existing.Err().ToString();
            return false;
        }
        auto rows = std::move(existing).Value();
        if (rows.Next()) {
            existing_id = rows.Int64(0);
        }
    }
    if (existing_id > 0) {
        // 窗口内合并：刷新正文与时间，并重新点亮未读（用户应看到最新一次互动）。
        auto merged = m_db.raw()->Exec(
            "UPDATE notifications SET content = ?, "
            "created_at = strftime('%s','now'), is_read = 0 WHERE id = ?",
            std::string(content), existing_id);
        if (!merged) {
            m_last_error = merged.Err().ToString();
            return false;
        }
        return true;
    }
    auto result = m_db.raw()->Exec(
        "INSERT INTO notifications(user_id, type, actor_id, video_id, content, is_read, "
        "created_at) VALUES(?, ?, NULLIF(?, 0), NULLIF(?, 0), ?, 0, "
        "strftime('%s','now'))",
        user_id, type_text, actor_id, video_id, std::string(content));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}


// ============================================================================
// 社交扩展（2.6 编辑/删除、6.3–6.5 消息、9.2–9.5 内容安全）
//
// 表由 EnsureSocialSchema() 懒建（不改 store/schema.sql，避免与并行 agent 冲突）：
//   direct_messages / user_blocks / video_deletions / notification_settings /
//   teen_mode_settings / hidden_comments / review_items / reports。
// 写路径全部显式事务；SQL 全部参数化。
// ============================================================================

namespace {

// G 内调用：用基座 sync::Mutex，等待时 park 而非阻塞 M。
go2cpp::sync::Mutex g_social_schema_mutex;
bool g_social_schema_ready = false;

const char* kSocialSchema[] = {
    "CREATE TABLE IF NOT EXISTS direct_messages("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " from_user_id INTEGER NOT NULL REFERENCES users(id),"
    " to_user_id INTEGER NOT NULL REFERENCES users(id),"
    " content TEXT NOT NULL, is_read INTEGER NOT NULL DEFAULT 0,"
    " created_at INTEGER NOT NULL)",
    "CREATE INDEX IF NOT EXISTS idx_dm_from ON direct_messages(from_user_id, to_user_id, id)",
    "CREATE INDEX IF NOT EXISTS idx_dm_to ON direct_messages(to_user_id, is_read, id)",
    "CREATE TABLE IF NOT EXISTS user_blocks("
    " blocker_id INTEGER NOT NULL REFERENCES users(id),"
    " blocked_id INTEGER NOT NULL REFERENCES users(id),"
    " created_at INTEGER NOT NULL, PRIMARY KEY(blocker_id, blocked_id))",
    "CREATE INDEX IF NOT EXISTS idx_blocks_blocked ON user_blocks(blocked_id)",
    "CREATE TABLE IF NOT EXISTS video_deletions("
    " video_id INTEGER PRIMARY KEY REFERENCES videos(id) ON DELETE CASCADE,"
    " prev_status TEXT NOT NULL DEFAULT 'published',"
    " deleted_at INTEGER NOT NULL, purge_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS notification_settings("
    " user_id INTEGER PRIMARY KEY REFERENCES users(id),"
    " dnd_enabled INTEGER NOT NULL DEFAULT 0,"
    " dnd_start TEXT NOT NULL DEFAULT '22:00',"
    " dnd_end TEXT NOT NULL DEFAULT '08:00', updated_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS teen_mode_settings("
    " user_id INTEGER PRIMARY KEY REFERENCES users(id),"
    " enabled INTEGER NOT NULL DEFAULT 0,"
    " daily_limit_minutes INTEGER NOT NULL DEFAULT 40, updated_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS hidden_comments("
    " comment_id INTEGER PRIMARY KEY REFERENCES comments(id) ON DELETE CASCADE,"
    " reason TEXT NOT NULL DEFAULT '', created_at INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS review_items("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " target_type TEXT NOT NULL CHECK(target_type IN ('video','comment')),"
    " target_id INTEGER NOT NULL,"
    " status TEXT NOT NULL DEFAULT 'pending'"
    " CHECK(status IN ('pending','approved','rejected')),"
    " reason TEXT NOT NULL DEFAULT '', reviewer_id INTEGER,"
    " created_at INTEGER NOT NULL, reviewed_at INTEGER NOT NULL DEFAULT 0)",
    "CREATE UNIQUE INDEX IF NOT EXISTS idx_review_pending"
    " ON review_items(target_type, target_id) WHERE status = 'pending'",
    "CREATE TABLE IF NOT EXISTS reports("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " reporter_id INTEGER NOT NULL REFERENCES users(id),"
    " target_type TEXT NOT NULL CHECK(target_type IN "
    "('video','comment','user','live_message','live_session')),"
    " target_id INTEGER NOT NULL,"
    " reason TEXT NOT NULL CHECK(reason IN ('porn','violence','infringement','spam')),"
    " detail TEXT NOT NULL DEFAULT '',"
    " status TEXT NOT NULL DEFAULT 'pending'"
    " CHECK(status IN ('pending','handled','dismissed')),"
    " handled_by INTEGER, handle_note TEXT NOT NULL DEFAULT '',"
    " created_at INTEGER NOT NULL, handled_at INTEGER NOT NULL DEFAULT 0,"
    " due_at INTEGER NOT NULL)",
    "CREATE INDEX IF NOT EXISTS idx_reports_status ON reports(status, created_at)",
    // ---- 10. 功能扩展（2026-11-30）：观看历史 / 稍后再看 / 评论点赞 ----
    "CREATE TABLE IF NOT EXISTS watch_history("
    " user_id INTEGER NOT NULL REFERENCES users(id),"
    " video_id INTEGER NOT NULL REFERENCES videos(id),"
    " progress_ms INTEGER NOT NULL DEFAULT 0,"
    " duration_ms INTEGER NOT NULL DEFAULT 0,"
    " updated_at INTEGER NOT NULL, PRIMARY KEY(user_id, video_id))",
    "CREATE INDEX IF NOT EXISTS idx_watch_history_user"
    " ON watch_history(user_id, updated_at DESC)",
    "CREATE TABLE IF NOT EXISTS watch_later("
    " user_id INTEGER NOT NULL REFERENCES users(id),"
    " video_id INTEGER NOT NULL REFERENCES videos(id),"
    " created_at INTEGER NOT NULL, PRIMARY KEY(user_id, video_id))",
    "CREATE INDEX IF NOT EXISTS idx_watch_later_user"
    " ON watch_later(user_id, created_at DESC)",
    "CREATE TABLE IF NOT EXISTS comment_likes("
    " user_id INTEGER NOT NULL REFERENCES users(id),"
    " comment_id INTEGER NOT NULL REFERENCES comments(id) ON DELETE CASCADE,"
    " created_at INTEGER NOT NULL, PRIMARY KEY(user_id, comment_id))",
    "CREATE INDEX IF NOT EXISTS idx_comment_likes_comment"
    " ON comment_likes(comment_id)",
};

DirectMessage ReadDirectMessage(const storage::Rows& row) {
    DirectMessage message;
    message.id = row.Int64(0);
    message.from_user_id = row.Int64(1);
    message.to_user_id = row.Int64(2);
    message.from_nickname = row.Text(3);
    message.to_nickname = row.Text(4);
    message.content = row.Text(5);
    message.is_read = row.Int64(6) != 0;
    message.created_at = row.Int64(7);
    return message;
}

constexpr const char* kMessageSelect =
    "SELECT m.id, m.from_user_id, m.to_user_id, f.nickname, t.nickname, "
    "m.content, m.is_read, m.created_at FROM direct_messages m "
    "JOIN users f ON f.id = m.from_user_id "
    "JOIN users t ON t.id = m.to_user_id ";

void FillReviewTarget(storage::DB* db, ReviewItem* item) {
    if (item->target_type == "video") {
        auto result = db->Query(
            "SELECT v.title, v.author_id, u.nickname FROM videos v "
            "JOIN users u ON u.id = v.author_id WHERE v.id = ?",
            item->target_id);
        if (!result) {
            return;
        }
        auto rows = std::move(result).Value();
        if (rows.Next()) {
            item->target_title = rows.Text(0);
            item->author_id = rows.Int64(1);
            item->author_nickname = rows.Text(2);
        }
    } else if (item->target_type == "comment") {
        auto result = db->Query(
            "SELECT c.content, c.user_id, u.nickname FROM comments c "
            "JOIN users u ON u.id = c.user_id WHERE c.id = ?",
            item->target_id);
        if (!result) {
            return;
        }
        auto rows = std::move(result).Value();
        if (rows.Next()) {
            item->target_content = rows.Text(0);
            item->target_title = item->target_content.size() > 60
                                     ? item->target_content.substr(0, 60) + "..."
                                     : item->target_content;
            item->author_id = rows.Int64(1);
            item->author_nickname = rows.Text(2);
        }
    }
}

// F10：reports.target_type 的 CHECK 需同时接受 live_message（L5）与 live_session（F10）。
// 早于 L5 的库只允许 video/comment/user，直接插入会被 SQLite 拒绝（SQLITE_CONSTRAINT）；
// SQLite 不支持原地修改 CHECK，故先读 sqlite_master 的 DDL，缺少 live_session 时用
// 「建新表 → 复制 → 换名」重建。重复启动幂等：DDL 已含 live_session 即跳过。
bool EnsureReportsTargetTypes(storage::DB* db, std::string* error) {
    auto found = db->Query(
        "SELECT sql FROM sqlite_master WHERE type = 'table' AND name = 'reports'");
    if (!found) {
        if (error != nullptr) *error = found.Err().ToString();
        return false;
    }
    std::string ddl;
    {
        auto rows = std::move(found).Value();
        if (!rows.Next()) {
            return true;  // 表不存在：kSocialSchema 已负责建表
        }
        ddl = rows.Text(0);
    }
    if (ddl.find("live_session") != std::string::npos) {
        return true;  // 新库或已迁移：两个直播目标类型同时写入
    }
    storage::Transaction transaction(*db);
    if (auto begin = transaction.Begin()) {
        if (error != nullptr) *error = begin.ToString();
        return false;
    }
    auto rebuilt = db->Exec(
        "DROP TABLE IF EXISTS reports_f10;"
        "CREATE TABLE reports_f10("
        " id INTEGER PRIMARY KEY AUTOINCREMENT,"
        " reporter_id INTEGER NOT NULL REFERENCES users(id),"
        " target_type TEXT NOT NULL CHECK(target_type IN "
        "('video','comment','user','live_message','live_session')),"
        " target_id INTEGER NOT NULL,"
        " reason TEXT NOT NULL CHECK(reason IN "
        "('porn','violence','infringement','spam')),"
        " detail TEXT NOT NULL DEFAULT '',"
        " status TEXT NOT NULL DEFAULT 'pending'"
        " CHECK(status IN ('pending','handled','dismissed')),"
        " handled_by INTEGER, handle_note TEXT NOT NULL DEFAULT '',"
        " created_at INTEGER NOT NULL, handled_at INTEGER NOT NULL DEFAULT 0,"
        " due_at INTEGER NOT NULL);"
        "INSERT INTO reports_f10(id, reporter_id, target_type, target_id, reason,"
        " detail, status, handled_by, handle_note, created_at, handled_at, due_at)"
        " SELECT id, reporter_id, target_type, target_id, reason, detail, status,"
        " handled_by, handle_note, created_at, handled_at, due_at FROM reports;"
        "DROP TABLE reports;"
        "ALTER TABLE reports_f10 RENAME TO reports;"
        "CREATE INDEX IF NOT EXISTS idx_reports_status"
        " ON reports(status, created_at);");
    if (!rebuilt) {
        transaction.Rollback();
        if (error != nullptr) *error = rebuilt.Err().ToString();
        return false;
    }
    if (auto commit = transaction.Commit()) {
        if (error != nullptr) *error = commit.ToString();
        return false;
    }
    return true;
}

}  // namespace

bool Dao::EnsureSocialSchema() {
    std::lock_guard<go2cpp::sync::Mutex> lock(g_social_schema_mutex);
    if (g_social_schema_ready) {
        return true;
    }
    for (const char* sql : kSocialSchema) {
        auto result = m_db.raw()->Exec(sql);
        if (!result) {
            m_last_error = result.Err().ToString();
            return false;
        }
    }
    if (!EnsureReportsTargetTypes(m_db.raw(), &m_last_error)) {
        return false;
    }
    g_social_schema_ready = true;
    return true;
}

// ---------------- 2.6 编辑 / 删除 / 恢复 ----------------

bool Dao::UpdateVideoMeta(std::int64_t video_id, std::int64_t author_id,
                          std::string_view title,
                          const std::vector<std::string>& tags,
                          std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    auto current = m_db.raw()->Query(
        "SELECT author_id, status FROM videos WHERE id = ?", video_id);
    if (!current) {
        return fail(current.Err().ToString());
    }
    {
        auto rows = std::move(current).Value();
        if (!rows.Next()) {
            return fail("video_not_found");
        }
        if (rows.Int64(0) != author_id) {
            return fail("forbidden");
        }
        if (rows.Text(1) == "deleted") {
            return fail("video_deleted");
        }
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE videos SET title = ? WHERE id = ? AND author_id = ?",
        std::string(title), video_id, author_id);
    if (!updated) {
        transaction.Rollback();
        return fail(updated.Err().ToString());
    }
    auto cleared = m_db.raw()->Exec("DELETE FROM video_tags WHERE video_id = ?", video_id);
    if (!cleared) {
        transaction.Rollback();
        return fail(cleared.Err().ToString());
    }
    for (const std::string& tag : tags) {
        auto inserted = m_db.raw()->Exec(
            "INSERT OR IGNORE INTO tags(name, video_count, created_at) "
            "VALUES(?, 0, strftime('%s','now'))",
            tag);
        if (!inserted) {
            transaction.Rollback();
            return fail(inserted.Err().ToString());
        }
        auto found = m_db.raw()->Query("SELECT id FROM tags WHERE name = ?", tag);
        if (!found) {
            transaction.Rollback();
            return fail(found.Err().ToString());
        }
        auto rows = std::move(found).Value();
        if (!rows.Next()) {
            transaction.Rollback();
            return fail("tag_not_found");
        }
        const std::int64_t tag_id = rows.Int64(0);
        auto linked = m_db.raw()->Exec(
            "INSERT OR IGNORE INTO video_tags(video_id, tag_id) VALUES(?, ?)",
            video_id, tag_id);
        if (!linked) {
            transaction.Rollback();
            return fail(linked.Err().ToString());
        }
    }
    auto recount = m_db.raw()->Exec(
        "UPDATE tags SET video_count = "
        "(SELECT COUNT(*) FROM video_tags vt WHERE vt.tag_id = tags.id)");
    if (!recount) {
        transaction.Rollback();
        return fail(recount.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return true;
}

bool Dao::SoftDeleteVideo(std::int64_t video_id, std::int64_t author_id,
                          std::string* prev_status, std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    auto current = m_db.raw()->Query(
        "SELECT author_id, status FROM videos WHERE id = ?", video_id);
    if (!current) {
        return fail(current.Err().ToString());
    }
    std::string status;
    {
        auto rows = std::move(current).Value();
        if (!rows.Next()) {
            return fail("video_not_found");
        }
        if (rows.Int64(0) != author_id) {
            return fail("forbidden");
        }
        status = rows.Text(1);
    }
    if (status == "deleted") {
        return fail("already_deleted");
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto recorded = m_db.raw()->Exec(
        "INSERT OR REPLACE INTO video_deletions(video_id, prev_status, deleted_at, "
        "purge_at) VALUES(?, ?, strftime('%s','now'), strftime('%s','now') + 604800)",
        video_id, status);
    if (!recorded) {
        transaction.Rollback();
        return fail(recorded.Err().ToString());
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE videos SET status = 'deleted' WHERE id = ? AND author_id = ?",
        video_id, author_id);
    if (!updated) {
        transaction.Rollback();
        return fail(updated.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    if (prev_status != nullptr) {
        *prev_status = status;
    }
    return true;
}

bool Dao::RestoreVideo(std::int64_t video_id, std::int64_t author_id,
                       std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    auto joined = m_db.raw()->Query(
        "SELECT v.author_id, d.prev_status, d.purge_at FROM video_deletions d "
        "JOIN videos v ON v.id = d.video_id WHERE d.video_id = ?",
        video_id);
    if (!joined) {
        return fail(joined.Err().ToString());
    }
    std::string prev;
    std::int64_t purge_at = 0;
    {
        auto rows = std::move(joined).Value();
        if (!rows.Next()) {
            return fail("not_in_recycle_bin");
        }
        if (rows.Int64(0) != author_id) {
            return fail("forbidden");
        }
        prev = rows.Text(1);
        purge_at = rows.Int64(2);
    }
    auto now = m_db.raw()->Query("SELECT strftime('%s','now')");
    if (!now) {
        return fail(now.Err().ToString());
    }
    std::int64_t current = 0;
    {
        auto rows = std::move(now).Value();
        if (rows.Next()) {
            current = rows.Int64(0);
        }
    }
    if (purge_at > 0 && current > purge_at) {
        return fail("recycle_expired");
    }
    if (prev != "draft" && prev != "reviewing" && prev != "published") {
        prev = "published";
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE videos SET status = ? WHERE id = ? AND author_id = ?", prev,
        video_id, author_id);
    if (!updated) {
        transaction.Rollback();
        return fail(updated.Err().ToString());
    }
    auto cleared = m_db.raw()->Exec(
        "DELETE FROM video_deletions WHERE video_id = ?", video_id);
    if (!cleared) {
        transaction.Rollback();
        return fail(cleared.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return true;
}

VideoDeletionInfo Dao::GetVideoDeletion(std::int64_t video_id) {
    VideoDeletionInfo info;
    auto result = m_db.raw()->Query(
        "SELECT prev_status, deleted_at, purge_at FROM video_deletions WHERE video_id = ?",
        video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return info;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return info;
    }
    info.deleted = true;
    info.prev_status = rows.Text(0);
    info.deleted_at = rows.Int64(1);
    info.purge_at = rows.Int64(2);
    return info;
}

std::vector<Video> Dao::ListRecycleBin(std::int64_t author_id, int limit) {
    std::vector<Video> videos;
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            ", d.deleted_at, d.purge_at FROM videos v "
                            "JOIN users u ON u.id = v.author_id "
                            "JOIN video_deletions d ON d.video_id = v.id "
                            "WHERE v.author_id = ? AND v.status = 'deleted' "
                            "ORDER BY d.deleted_at DESC LIMIT ?";
    auto result = m_db.raw()->Query(
        sql, author_id, static_cast<std::int64_t>(std::max(1, limit)));
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Video video = ReadVideo(rows);
        video.tags = LoadTags(video.id);
        videos.push_back(std::move(video));
    }
    return videos;
}

std::vector<Dao::DraftVideoRow> Dao::ListDrafts(std::int64_t author_id, int limit) {
    std::vector<DraftVideoRow> drafts;
    // H40：草稿箱只查本人；status != published（draft/reviewing/rejected）且未删除。
    // 转码状态来自 video_uploads，LEFT JOIN 保证旧草稿没有上传行时也能列出。
    const std::string sql =
        std::string("SELECT ") + kVideoColumns +
        ", COALESCE(t.transcode_status, 'pending'),"
        " COALESCE(t.transcode_error, '')"
        " FROM videos v JOIN users u ON u.id = v.author_id"
        " LEFT JOIN video_uploads t ON t.video_id = v.id"
        " WHERE v.author_id = ? AND v.status <> 'published' AND v.status <> 'deleted'"
        " ORDER BY v.created_at DESC, v.id DESC LIMIT ?";
    auto result = m_db.raw()->Query(
        sql, author_id, static_cast<std::int64_t>(std::max(1, limit)));
    if (!result) {
        m_last_error = result.Err().ToString();
        return drafts;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        DraftVideoRow row;
        row.video = ReadVideo(rows);
        row.video.tags = LoadTags(row.video.id);
        row.transcode_status = rows.Text(20);
        row.transcode_error = rows.Text(21);
        drafts.push_back(std::move(row));
    }
    return drafts;
}

// ---------------- 6.3 私信 ----------------

std::optional<DirectMessage> Dao::SendMessage(std::int64_t from_user_id,
                                              std::int64_t to_user_id,
                                              std::string_view content,
                                              std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<DirectMessage>{};
    };
    if (!EnsureSocialSchema()) {
        return fail(m_last_error);
    }
    if (from_user_id == to_user_id) {
        return fail("cannot_message_self");
    }
    if (!GetUser(to_user_id)) {
        return fail("user_not_found");
    }
    if (IsBlocked(from_user_id, to_user_id)) {
        return fail("blocked");
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO direct_messages(from_user_id, to_user_id, content, is_read, "
        "created_at) VALUES(?, ?, ?, 0, strftime('%s','now'))",
        from_user_id, to_user_id, std::string(content));
    if (!inserted) {
        return fail(inserted.Err().ToString());
    }
    const std::int64_t id = m_db.raw()->LastInsertRowId();
    auto result = m_db.raw()->Query(std::string(kMessageSelect) + "WHERE m.id = ?", id);
    if (!result) {
        return fail(result.Err().ToString());
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return fail("message_not_found");
    }
    return ReadDirectMessage(rows);
}

std::vector<Conversation> Dao::ListConversations(std::int64_t user_id, int limit) {
    std::vector<Conversation> conversations;
    if (!EnsureSocialSchema()) {
        return conversations;
    }
    const std::string sql =
        "SELECT p.id, p.nickname, p.avatar_path, m.content, m.created_at, "
        "(SELECT COUNT(*) FROM direct_messages x WHERE x.from_user_id = p.id "
        " AND x.to_user_id = ? AND x.is_read = 0) "
        "FROM direct_messages m JOIN users p ON p.id = CASE WHEN m.from_user_id = ? "
        "THEN m.to_user_id ELSE m.from_user_id END "
        "WHERE m.id IN (SELECT MAX(id) FROM direct_messages "
        " WHERE from_user_id = ? OR to_user_id = ? "
        " GROUP BY CASE WHEN from_user_id = ? THEN to_user_id ELSE from_user_id END) "
        "ORDER BY m.id DESC LIMIT ?";
    auto result = m_db.raw()->Query(sql, user_id, user_id, user_id, user_id, user_id,
                                    static_cast<std::int64_t>(std::max(1, limit)));
    if (!result) {
        m_last_error = result.Err().ToString();
        return conversations;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Conversation conversation;
        conversation.user_id = rows.Int64(0);
        conversation.nickname = rows.Text(1);
        conversation.avatar_path = rows.Text(2);
        conversation.last_message = rows.Text(3);
        conversation.last_at = rows.Int64(4);
        conversation.unread = rows.Int64(5);
        conversations.push_back(std::move(conversation));
    }
    return conversations;
}

std::vector<DirectMessage> Dao::ListMessages(std::int64_t user_id,
                                             std::int64_t peer_id, int limit,
                                             std::int64_t before_id,
                                             bool mark_read) {
    std::vector<DirectMessage> messages;
    if (!EnsureSocialSchema()) {
        return messages;
    }
    if (mark_read) {
        auto updated = m_db.raw()->Exec(
            "UPDATE direct_messages SET is_read = 1 WHERE to_user_id = ? "
            "AND from_user_id = ? AND is_read = 0",
            user_id, peer_id);
        if (!updated) {
            m_last_error = updated.Err().ToString();
            return messages;
        }
    }
    const std::string sql =
        std::string(kMessageSelect) +
        "WHERE ((m.from_user_id = ? AND m.to_user_id = ?) OR "
        "(m.from_user_id = ? AND m.to_user_id = ?))" +
        (before_id > 0 ? " AND m.id < ?" : "") + " ORDER BY m.id DESC LIMIT ?";
    const std::int64_t limit64 = static_cast<std::int64_t>(std::max(1, limit));
    auto result = before_id > 0
                      ? m_db.raw()->Query(sql, user_id, peer_id, peer_id, user_id,
                                          before_id, limit64)
                      : m_db.raw()->Query(sql, user_id, peer_id, peer_id, user_id,
                                          limit64);
    if (!result) {
        m_last_error = result.Err().ToString();
        return messages;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        messages.push_back(ReadDirectMessage(rows));
    }
    return messages;
}

std::int64_t Dao::UnreadMessages(std::int64_t user_id) {
    if (!EnsureSocialSchema()) {
        return 0;
    }
    auto result = m_db.raw()->Query(
        "SELECT COUNT(*) FROM direct_messages WHERE to_user_id = ? AND is_read = 0",
        user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return 0;
    }
    auto rows = std::move(result).Value();
    return rows.Next() ? rows.Int64(0) : 0;
}

// ---------------- 6.4 免打扰 ----------------

NotificationSettings Dao::GetNotificationSettings(std::int64_t user_id) {
    NotificationSettings settings;
    settings.user_id = user_id;
    if (!EnsureSocialSchema()) {
        return settings;
    }
    auto result = m_db.raw()->Query(
        "SELECT dnd_enabled, dnd_start, dnd_end, updated_at "
        "FROM notification_settings WHERE user_id = ?",
        user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return settings;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return settings;
    }
    settings.dnd_enabled = rows.Int64(0) != 0;
    settings.dnd_start = rows.Text(1);
    settings.dnd_end = rows.Text(2);
    settings.updated_at = rows.Int64(3);
    return settings;
}

bool Dao::SaveNotificationSettings(std::int64_t user_id, bool enabled,
                                   std::string_view start, std::string_view end,
                                   std::string* error) {
    if (!EnsureSocialSchema()) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto result = m_db.raw()->Exec(
        "INSERT INTO notification_settings(user_id, dnd_enabled, dnd_start, dnd_end, "
        "updated_at) VALUES(?, ?, ?, ?, strftime('%s','now')) "
        "ON CONFLICT(user_id) DO UPDATE SET dnd_enabled = excluded.dnd_enabled, "
        "dnd_start = excluded.dnd_start, dnd_end = excluded.dnd_end, "
        "updated_at = excluded.updated_at",
        user_id, enabled ? 1 : 0, std::string(start), std::string(end));
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return true;
}

// ---------------- 9.2 人审 ----------------

int Dao::SyncReviewQueue() {
    if (!EnsureSocialSchema()) {
        return -1;
    }
    auto result = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO review_items(target_type, target_id, status, reason, "
        "created_at) SELECT 'video', id, 'pending', '发布待审', "
        "strftime('%s','now') FROM videos WHERE status = 'reviewing'");
    if (!result) {
        m_last_error = result.Err().ToString();
        return -1;
    }
    return m_db.raw()->Changes();
}

bool Dao::AddReviewItem(std::string_view target_type, std::int64_t target_id,
                        std::string_view reason) {
    if (!EnsureSocialSchema()) {
        return false;
    }
    auto result = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO review_items(target_type, target_id, status, reason, "
        "created_at) VALUES(?, ?, 'pending', ?, strftime('%s','now'))",
        std::string(target_type), target_id, std::string(reason));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

std::vector<ReviewItem> Dao::ListReviewQueue(std::string_view status, int limit) {
    std::vector<ReviewItem> items;
    if (!EnsureSocialSchema()) {
        return items;
    }
    const std::string where = status.empty() ? std::string() : " WHERE status = ?";
    const std::string sql =
        "SELECT id, target_type, target_id, status, reason, created_at, reviewed_at "
        "FROM review_items" + where + " ORDER BY id DESC LIMIT ?";
    auto result = status.empty()
                      ? m_db.raw()->Query(sql,
                                          static_cast<std::int64_t>(std::max(1, limit)))
                      : m_db.raw()->Query(sql, std::string(status),
                                          static_cast<std::int64_t>(std::max(1, limit)));
    if (!result) {
        m_last_error = result.Err().ToString();
        return items;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        ReviewItem item;
        item.id = rows.Int64(0);
        item.target_type = rows.Text(1);
        item.target_id = rows.Int64(2);
        item.status = rows.Text(3);
        item.reason = rows.Text(4);
        item.created_at = rows.Int64(5);
        item.reviewed_at = rows.Int64(6);
        FillReviewTarget(m_db.raw(), &item);
        items.push_back(std::move(item));
    }
    return items;
}

std::optional<ReviewItem> Dao::GetReviewItem(std::int64_t review_id) {
    if (!EnsureSocialSchema()) {
        return std::nullopt;
    }
    auto result = m_db.raw()->Query(
        "SELECT id, target_type, target_id, status, reason, created_at, reviewed_at "
        "FROM review_items WHERE id = ?",
        review_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    ReviewItem item;
    item.id = rows.Int64(0);
    item.target_type = rows.Text(1);
    item.target_id = rows.Int64(2);
    item.status = rows.Text(3);
    item.reason = rows.Text(4);
    item.created_at = rows.Int64(5);
    item.reviewed_at = rows.Int64(6);
    FillReviewTarget(m_db.raw(), &item);
    return item;
}

bool Dao::ReviewAction(std::int64_t review_id, std::int64_t admin_id, bool approve,
                       std::string_view reason, std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    auto item = GetReviewItem(review_id);
    if (!item) {
        return fail("review_not_found");
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    const std::string new_status = approve ? "approved" : "rejected";
    const std::string reason_text = std::string(reason);
    if (item->target_type == "video") {
        auto updated = m_db.raw()->Exec(
            "UPDATE videos SET status = ? WHERE id = ?",
            approve ? std::string("published") : std::string("rejected"),
            item->target_id);
        if (!updated) {
            transaction.Rollback();
            return fail(updated.Err().ToString());
        }
        // P2-8：审核结果按「作者 + 视频」去重；带标题让不同视频的通知可区分。
        const std::string content =
            approve ? "你的视频《" + item->target_title + "》已通过审核并发布"
                    : "你的视频《" + item->target_title + "》未通过审核：" +
                          reason_text;
        if (!AddNotification(item->author_id, "review", 0, item->target_id,
                             content)) {
            transaction.Rollback();
            return fail(m_last_error);
        }
    } else if (item->target_type == "comment") {
        if (approve) {
            auto cleared = m_db.raw()->Exec(
                "DELETE FROM hidden_comments WHERE comment_id = ?", item->target_id);
            if (!cleared) {
                transaction.Rollback();
                return fail(cleared.Err().ToString());
            }
        } else {
            auto hidden = m_db.raw()->Exec(
                "INSERT OR REPLACE INTO hidden_comments(comment_id, reason, created_at) "
                "VALUES(?, ?, strftime('%s','now'))",
                item->target_id, reason_text);
            if (!hidden) {
                transaction.Rollback();
                return fail(hidden.Err().ToString());
            }
        }
        const std::string content =
            approve ? "你的评论已通过审核"
                    : "你的评论因「" + reason_text + "」被隐藏";
        // 评论审核的 video_id 为 0：AddNotification 对这类 review 不去重。
        if (!AddNotification(item->author_id, "review", admin_id, 0, content)) {
            transaction.Rollback();
            return fail(m_last_error);
        }
    } else {
        transaction.Rollback();
        return fail("unsupported_target");
    }
    auto reviewed = m_db.raw()->Exec(
        "UPDATE review_items SET status = ?, reason = CASE WHEN ? = '' THEN reason "
        "ELSE ? END, reviewer_id = ?, reviewed_at = strftime('%s','now') WHERE id = ?",
        new_status, reason_text, reason_text, admin_id, review_id);
    if (!reviewed) {
        transaction.Rollback();
        return fail(reviewed.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return true;
}

bool Dao::HideComment(std::int64_t comment_id, std::string_view reason) {
    if (!EnsureSocialSchema()) {
        return false;
    }
    auto result = m_db.raw()->Exec(
        "INSERT OR REPLACE INTO hidden_comments(comment_id, reason, created_at) "
        "VALUES(?, ?, strftime('%s','now'))",
        comment_id, std::string(reason));
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

bool Dao::IsCommentHidden(std::int64_t comment_id) {
    if (!EnsureSocialSchema()) {
        return false;
    }
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM hidden_comments WHERE comment_id = ?", comment_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

// ---------------- 9.3 举报 ----------------

std::optional<Report> Dao::CreateReport(std::int64_t reporter_id,
                                        std::string_view target_type,
                                        std::int64_t target_id,
                                        std::string_view reason,
                                        std::string_view detail,
                                        std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return std::optional<Report>{};
    };
    if (!EnsureSocialSchema()) {
        return fail(m_last_error);
    }
    if (target_type != "video" && target_type != "comment" &&
        target_type != "user" && target_type != "live_message" &&
        target_type != "live_session") {
        return fail("invalid_target_type");
    }
    if (reason != "porn" && reason != "violence" && reason != "infringement" &&
        reason != "spam") {
        return fail("invalid_reason");
    }
    bool exists = false;
    if (target_type == "video") {
        exists = VideoExists(target_id);
    } else if (target_type == "user") {
        exists = GetUser(target_id).has_value();
    } else if (target_type == "live_session") {
        // F10：房间级举报校验直播场次存在，防伪造/清理后的 id。
        auto found = m_db.raw()->Query("SELECT 1 FROM live_sessions WHERE id = ?",
                                       target_id);
        if (found) {
            auto rows = std::move(found).Value();
            exists = rows.Next();
        }
    } else if (target_type == "live_message") {
        // L5：直播弹幕与评论同属「内容」类目标，单独查 live_messages 防伪造 id。
        auto found = m_db.raw()->Query("SELECT 1 FROM live_messages WHERE id = ?",
                                       target_id);
        if (found) {
            auto rows = std::move(found).Value();
            exists = rows.Next();
        }
    } else {
        auto found = m_db.raw()->Query("SELECT 1 FROM comments WHERE id = ?", target_id);
        if (found) {
            auto rows = std::move(found).Value();
            exists = rows.Next();
        }
    }
    if (!exists) {
        return fail("target_not_found");
    }
    auto duplicate = m_db.raw()->Query(
        "SELECT id FROM reports WHERE reporter_id = ? AND target_type = ? "
        "AND target_id = ? AND status = 'pending' ORDER BY id DESC LIMIT 1",
        reporter_id, std::string(target_type), target_id);
    if (duplicate) {
        auto rows = std::move(duplicate).Value();
        if (rows.Next()) {
            return GetReport(rows.Int64(0));
        }
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO reports(reporter_id, target_type, target_id, reason, detail, "
        "status, created_at, due_at) VALUES(?, ?, ?, ?, ?, 'pending', "
        "strftime('%s','now'), strftime('%s','now') + 86400)",
        reporter_id, std::string(target_type), target_id, std::string(reason),
        std::string(detail));
    if (!inserted) {
        return fail(inserted.Err().ToString());
    }
    const std::int64_t id = m_db.raw()->LastInsertRowId();
    if (target_type == "video" || target_type == "comment") {
        AddReviewItem(target_type, target_id, "被举报");
    }
    return GetReport(id);
}

std::optional<Report> Dao::GetReport(std::int64_t report_id) {
    if (!EnsureSocialSchema()) {
        return std::nullopt;
    }
    auto result = m_db.raw()->Query(
        "SELECT r.id, r.reporter_id, u.nickname, r.target_type, r.target_id, "
        "r.reason, r.detail, r.status, COALESCE(r.handled_by, 0), "
        "COALESCE(r.handle_note, ''), r.created_at, r.handled_at, r.due_at "
        "FROM reports r JOIN users u ON u.id = r.reporter_id WHERE r.id = ?",
        report_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    Report report;
    report.id = rows.Int64(0);
    report.reporter_id = rows.Int64(1);
    report.reporter_nickname = rows.Text(2);
    report.target_type = rows.Text(3);
    report.target_id = rows.Int64(4);
    report.reason = rows.Text(5);
    report.detail = rows.Text(6);
    report.status = rows.Text(7);
    report.handled_by = rows.Int64(8);
    report.handle_note = rows.Text(9);
    report.created_at = rows.Int64(10);
    report.handled_at = rows.Int64(11);
    report.due_at = rows.Int64(12);
    return report;
}

std::vector<Report> Dao::ListReports(std::string_view status, int limit) {
    std::vector<Report> reports;
    if (!EnsureSocialSchema()) {
        return reports;
    }
    const std::string sql =
        "SELECT r.id, r.reporter_id, u.nickname, r.target_type, r.target_id, "
        "r.reason, r.detail, r.status, COALESCE(r.handled_by, 0), "
        "COALESCE(r.handle_note, ''), r.created_at, r.handled_at, r.due_at "
        "FROM reports r JOIN users u ON u.id = r.reporter_id" +
        (status.empty() ? std::string() : " WHERE r.status = ?") +
        " ORDER BY r.id DESC LIMIT ?";
    auto result = status.empty()
                      ? m_db.raw()->Query(sql,
                                          static_cast<std::int64_t>(std::max(1, limit)))
                      : m_db.raw()->Query(sql, std::string(status),
                                          static_cast<std::int64_t>(std::max(1, limit)));
    if (!result) {
        m_last_error = result.Err().ToString();
        return reports;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Report report;
        report.id = rows.Int64(0);
        report.reporter_id = rows.Int64(1);
        report.reporter_nickname = rows.Text(2);
        report.target_type = rows.Text(3);
        report.target_id = rows.Int64(4);
        report.reason = rows.Text(5);
        report.detail = rows.Text(6);
        report.status = rows.Text(7);
        report.handled_by = rows.Int64(8);
        report.handle_note = rows.Text(9);
        report.created_at = rows.Int64(10);
        report.handled_at = rows.Int64(11);
        report.due_at = rows.Int64(12);
        reports.push_back(std::move(report));
    }
    return reports;
}

bool Dao::HandleReport(std::int64_t report_id, std::int64_t admin_id,
                       std::string_view action, std::string_view note,
                       std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    // L6：处置弹幕前确保隐藏表存在（旧库/旧 schema 文件也能安全写入）。
    if (!EnsureLiveHideSchema(nullptr)) {
        return fail(m_last_error);
    }
    auto report = GetReport(report_id);
    if (!report) {
        return fail("report_not_found");
    }
    if (report->status != "pending") {
        return fail("already_handled");
    }
    const std::string action_text(action);
    if (action_text != "remove" && action_text != "dismiss" &&
        action_text != "warn") {
        return fail("invalid_action");
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    if (action_text == "remove") {
        if (report->target_type == "video") {
            auto prev = m_db.raw()->Query("SELECT status FROM videos WHERE id = ?",
                                          report->target_id);
            std::string prev_status = "published";
            if (prev) {
                auto rows = std::move(prev).Value();
                if (rows.Next()) {
                    prev_status = rows.Text(0);
                }
            }
            auto removed = m_db.raw()->Exec(
                "UPDATE videos SET status = 'deleted' WHERE id = ?",
                report->target_id);
            if (!removed) {
                transaction.Rollback();
                return fail(removed.Err().ToString());
            }
            auto recorded = m_db.raw()->Exec(
                "INSERT OR REPLACE INTO video_deletions(video_id, prev_status, "
                "deleted_at, purge_at) VALUES(?, ?, strftime('%s','now'), "
                "strftime('%s','now') + 604800)",
                report->target_id, prev_status);
            if (!recorded) {
                transaction.Rollback();
                return fail(recorded.Err().ToString());
            }
            m_db.raw()->Exec(
                "UPDATE review_items SET status = 'rejected', reviewer_id = ?, "
                "reason = '举报下架', reviewed_at = strftime('%s','now') "
                "WHERE target_type = 'video' AND target_id = ? AND status = 'pending'",
                admin_id, report->target_id);
        } else if (report->target_type == "comment") {
            auto hidden = m_db.raw()->Exec(
                "INSERT OR REPLACE INTO hidden_comments(comment_id, reason, created_at) "
                "VALUES(?, '举报下架', strftime('%s','now'))",
                report->target_id);
            if (!hidden) {
                transaction.Rollback();
                return fail(hidden.Err().ToString());
            }
            m_db.raw()->Exec(
                "UPDATE review_items SET status = 'rejected', reviewer_id = ?, "
                "reason = '举报下架', reviewed_at = strftime('%s','now') "
                "WHERE target_type = 'comment' AND target_id = ? AND status = 'pending'",
                admin_id, report->target_id);
        } else if (report->target_type == "live_message") {
            // L6：下架 = 写隐藏表（INSERT OR IGNORE 幂等），不物理删除；
            // 消息若已不存在则跳过写入，但举报仍按 handled 收口。
            std::int64_t session_id = 0;
            auto owner = m_db.raw()->Query(
                "SELECT session_id FROM live_messages WHERE id = ?", report->target_id);
            if (!owner) {
                transaction.Rollback();
                return fail(owner.Err().ToString());
            }
            {
                auto rows = std::move(owner).Value();
                if (rows.Next()) {
                    session_id = rows.Int64(0);
                }
            }
            if (session_id != 0) {
                auto hidden = m_db.raw()->Exec(
                    "INSERT OR IGNORE INTO hidden_live_messages"
                    "(message_id, session_id, hidden_by, reason, created_at) "
                    "VALUES(?, ?, ?, '举报下架', strftime('%s','now'))",
                    report->target_id, session_id, admin_id);
                if (!hidden) {
                    transaction.Rollback();
                    return fail(hidden.Err().ToString());
                }
            }
        }
    }
    const std::string final_status =
        action_text == "dismiss" ? "dismissed" : "handled";
    auto updated = m_db.raw()->Exec(
        "UPDATE reports SET status = ?, handled_by = ?, handle_note = ?, "
        "handled_at = strftime('%s','now') WHERE id = ?",
        final_status, admin_id, std::string(note), report_id);
    if (!updated) {
        transaction.Rollback();
        return fail(updated.Err().ToString());
    }
    const std::string content =
        action_text == "remove"
            ? "你的举报已处理：内容已下架。回执：" + std::string(note)
            : (action_text == "warn" ? "你的举报已处理：已警告对方。回执：" +
                                           std::string(note)
                                     : "你的举报已处理：未发现违规。回执：" +
                                           std::string(note));
    auto notified = m_db.raw()->Exec(
        "INSERT INTO notifications(user_id, type, actor_id, video_id, content, "
        "is_read, created_at) VALUES(?, 'system', ?, NULL, ?, 0, "
        "strftime('%s','now'))",
        report->reporter_id, admin_id, content);
    if (!notified) {
        transaction.Rollback();
        return fail(notified.Err().ToString());
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    return true;
}

// ---------------- 9.4 拉黑 ----------------

bool Dao::BlockUser(std::int64_t user_id, std::int64_t target_id, bool* created,
                    std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (!EnsureSocialSchema()) {
        return fail(m_last_error);
    }
    if (user_id == target_id) {
        return fail("cannot_block_self");
    }
    if (!GetUser(target_id)) {
        return fail("user_not_found");
    }
    auto existing = m_db.raw()->Query(
        "SELECT 1 FROM user_blocks WHERE blocker_id = ? AND blocked_id = ?", user_id,
        target_id);
    bool already = false;
    if (existing) {
        auto rows = std::move(existing).Value();
        already = rows.Next();
    }
    if (!already) {
        auto inserted = m_db.raw()->Exec(
            "INSERT OR IGNORE INTO user_blocks(blocker_id, blocked_id, created_at) "
            "VALUES(?, ?, strftime('%s','now'))",
            user_id, target_id);
        if (!inserted) {
            return fail(inserted.Err().ToString());
        }
    }
    if (created != nullptr) {
        *created = !already;
    }
    return true;
}

bool Dao::UnblockUser(std::int64_t user_id, std::int64_t target_id, bool* removed) {
    if (!EnsureSocialSchema()) {
        return false;
    }
    auto existing = m_db.raw()->Query(
        "SELECT 1 FROM user_blocks WHERE blocker_id = ? AND blocked_id = ?", user_id,
        target_id);
    bool present = false;
    if (existing) {
        auto rows = std::move(existing).Value();
        present = rows.Next();
    }
    if (present) {
        auto deleted = m_db.raw()->Exec(
            "DELETE FROM user_blocks WHERE blocker_id = ? AND blocked_id = ?", user_id,
            target_id);
        if (!deleted) {
            m_last_error = deleted.Err().ToString();
            return false;
        }
    }
    if (removed != nullptr) {
        *removed = present;
    }
    return true;
}

bool Dao::IsBlocked(std::int64_t user_a, std::int64_t user_b) {
    if (user_a <= 0 || user_b <= 0 || user_a == user_b) {
        return false;
    }
    if (!EnsureSocialSchema()) {
        return false;
    }
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM user_blocks WHERE (blocker_id = ? AND blocked_id = ?) "
        "OR (blocker_id = ? AND blocked_id = ?) LIMIT 1",
        user_a, user_b, user_b, user_a);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

std::vector<User> Dao::ListBlockedUsers(std::int64_t user_id) {
    std::vector<User> users;
    if (!EnsureSocialSchema()) {
        return users;
    }
    auto result = m_db.raw()->Query(
        "SELECT u.id, u.username, u.nickname, u.avatar_path, u.bio, u.created_at, "
        "u.status FROM user_blocks b JOIN users u ON u.id = b.blocked_id "
        "WHERE b.blocker_id = ? ORDER BY b.created_at DESC",
        user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return users;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        users.push_back(ReadUser(rows));
    }
    return users;
}

// ---------------- 9.5 青少年模式 ----------------

TeenModeSettings Dao::GetTeenMode(std::int64_t user_id) {
    TeenModeSettings settings;
    settings.user_id = user_id;
    if (!EnsureSocialSchema()) {
        return settings;
    }
    auto result = m_db.raw()->Query(
        "SELECT enabled, daily_limit_minutes, updated_at FROM teen_mode_settings "
        "WHERE user_id = ?",
        user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return settings;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return settings;
    }
    settings.enabled = rows.Int64(0) != 0;
    settings.daily_limit_minutes = static_cast<int>(rows.Int64(1));
    settings.updated_at = rows.Int64(2);
    return settings;
}

bool Dao::SaveTeenMode(std::int64_t user_id, bool enabled, int daily_limit_minutes,
                       std::string* error) {
    if (!EnsureSocialSchema()) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto result = m_db.raw()->Exec(
        "INSERT INTO teen_mode_settings(user_id, enabled, daily_limit_minutes, "
        "updated_at) VALUES(?, ?, ?, strftime('%s','now')) "
        "ON CONFLICT(user_id) DO UPDATE SET enabled = excluded.enabled, "
        "daily_limit_minutes = excluded.daily_limit_minutes, "
        "updated_at = excluded.updated_at",
        user_id, enabled ? 1 : 0, static_cast<std::int64_t>(daily_limit_minutes));
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return true;
}


// ============================================================================
// 10. 功能扩展（2026-11-30）：观看历史 / 稍后再看 / 评论点赞
// 表由 EnsureEngageSchema() 懒建；写路径显式事务；SQL 全部参数化。
// ============================================================================

namespace {

// G 内调用：用基座 sync::Mutex，等待时 park 而非阻塞 M。
go2cpp::sync::Mutex g_engage_schema_mutex;
bool g_engage_schema_ready = false;

}  // namespace

bool Dao::EnsureEngageSchema() {
    std::lock_guard<go2cpp::sync::Mutex> lock(g_engage_schema_mutex);
    if (g_engage_schema_ready) {
        return true;
    }
    // 复用 kSocialSchema 中本段的追加项：按前缀筛选，避免重复维护两份 SQL。
    for (const char* sql : kSocialSchema) {
        const std::string_view text(sql);
        if (text.find("watch_history") == std::string_view::npos &&
            text.find("watch_later") == std::string_view::npos &&
            text.find("comment_likes") == std::string_view::npos) {
            continue;
        }
        auto result = m_db.raw()->Exec(sql);
        if (!result) {
            m_last_error = result.Err().ToString();
            return false;
        }
    }
    g_engage_schema_ready = true;
    return true;
}

bool Dao::UpsertWatchProgress(std::int64_t user_id, std::int64_t video_id,
                              std::int64_t progress_ms, std::int64_t duration_ms) {
    if (!EnsureEngageSchema()) {
        return false;
    }
    auto result = m_db.raw()->Exec(
        "INSERT INTO watch_history(user_id, video_id, progress_ms, duration_ms, "
        "updated_at) VALUES(?, ?, ?, ?, strftime('%s','now')) "
        "ON CONFLICT(user_id, video_id) DO UPDATE SET "
        "progress_ms = excluded.progress_ms, duration_ms = excluded.duration_ms, "
        "updated_at = excluded.updated_at",
        user_id, video_id, progress_ms, duration_ms);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

std::vector<WatchHistoryItem> Dao::ListWatchHistory(std::int64_t user_id, int limit) {
    std::vector<WatchHistoryItem> items;
    if (!EnsureEngageSchema()) {
        return items;
    }
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            ", h.progress_ms, h.duration_ms, h.updated_at"
                            " FROM watch_history h JOIN videos v ON v.id = h.video_id"
                            " JOIN users u ON u.id = v.author_id"
                            " WHERE h.user_id = ? AND v.status = 'published'"
                            " AND v.taken_down = 0"
                            " ORDER BY h.updated_at DESC LIMIT ?";
    auto result = m_db.raw()->Query(sql, user_id, static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return items;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        WatchHistoryItem item;
        item.video = ReadVideo(rows);
        item.video.tags = LoadTags(item.video.id);
        item.progress_ms = rows.Int64(20);
        item.duration_ms = rows.Int64(21);
        item.updated_at = rows.Int64(22);
        items.push_back(std::move(item));
    }
    return items;
}

std::optional<WatchHistoryItem> Dao::GetWatchProgress(std::int64_t user_id,
                                                      std::int64_t video_id) {
    if (!EnsureEngageSchema()) {
        return std::nullopt;
    }
    auto result = m_db.raw()->Query(
        "SELECT progress_ms, duration_ms, updated_at FROM watch_history"
        " WHERE user_id = ? AND video_id = ?",
        user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    WatchHistoryItem item;
    item.video.id = video_id;
    item.progress_ms = rows.Int64(0);
    item.duration_ms = rows.Int64(1);
    item.updated_at = rows.Int64(2);
    return item;
}

int Dao::ClearWatchHistory(std::int64_t user_id) {
    if (!EnsureEngageSchema()) {
        return -1;
    }
    auto result = m_db.raw()->Exec("DELETE FROM watch_history WHERE user_id = ?", user_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return -1;
    }
    return static_cast<int>(result.Value().changes);
}

bool Dao::DeleteWatchHistory(std::int64_t user_id, std::int64_t video_id) {
    if (!EnsureEngageSchema()) {
        return false;
    }
    auto result = m_db.raw()->Exec(
        "DELETE FROM watch_history WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return result.Value().changes > 0;
}

bool Dao::AddWatchLater(std::int64_t user_id, std::int64_t video_id, bool* created,
                        std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (!EnsureEngageSchema()) {
        return fail(m_last_error);
    }
    auto video = m_db.raw()->Query(
        "SELECT 1 FROM videos WHERE id = ? AND status = 'published' AND taken_down = 0",
        video_id);
    if (!video) {
        return fail(video.Err().ToString());
    }
    {
        auto rows = std::move(video).Value();
        if (!rows.Next()) {
            return fail("video_not_found");
        }
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO watch_later(user_id, video_id, created_at)"
        " VALUES(?, ?, strftime('%s','now'))",
        user_id, video_id);
    if (!inserted) {
        return fail(inserted.Err().ToString());
    }
    if (created != nullptr) {
        *created = inserted.Value().changes > 0;
    }
    return true;
}

bool Dao::RemoveWatchLater(std::int64_t user_id, std::int64_t video_id, bool* removed,
                           std::string* error) {
    if (!EnsureEngageSchema()) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto result = m_db.raw()->Exec(
        "DELETE FROM watch_later WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    if (removed != nullptr) {
        *removed = result.Value().changes > 0;
    }
    return true;
}

bool Dao::IsWatchLater(std::int64_t user_id, std::int64_t video_id) {
    if (!EnsureEngageSchema()) {
        return false;
    }
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM watch_later WHERE user_id = ? AND video_id = ?", user_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

std::vector<Video> Dao::ListWatchLater(std::int64_t user_id, int limit) {
    std::vector<Video> videos;
    if (!EnsureEngageSchema()) {
        return videos;
    }
    const std::string sql = std::string("SELECT ") + kVideoColumns +
                            " FROM watch_later w JOIN videos v ON v.id = w.video_id"
                            " JOIN users u ON u.id = v.author_id"
                            " WHERE w.user_id = ? AND v.status = 'published'"
                            " AND v.taken_down = 0"
                            " ORDER BY w.created_at DESC LIMIT ?";
    auto result = m_db.raw()->Query(sql, user_id, static_cast<std::int64_t>(limit));
    if (!result) {
        m_last_error = result.Err().ToString();
        return videos;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        Video video = ReadVideo(rows);
        video.tags = LoadTags(video.id);
        videos.push_back(std::move(video));
    }
    return videos;
}

namespace {

/// @brief 读评论当前点赞数；评论不存在返回 nullopt。
std::optional<std::int64_t> ReadCommentLikes(storage::DB* db, std::int64_t comment_id) {
    auto result = db->Query("SELECT like_count FROM comments WHERE id = ?", comment_id);
    if (!result) {
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    return rows.Int64(0);
}

}  // namespace

bool Dao::AddCommentLike(std::int64_t user_id, std::int64_t comment_id, bool* created,
                         std::int64_t* like_count, std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (!EnsureEngageSchema()) {
        return fail(m_last_error);
    }
    if (!ReadCommentLikes(m_db.raw(), comment_id)) {
        return fail("comment_not_found");
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO comment_likes(user_id, comment_id, created_at)"
        " VALUES(?, ?, strftime('%s','now'))",
        user_id, comment_id);
    if (!inserted) {
        transaction.Rollback();
        return fail(inserted.Err().ToString());
    }
    const bool did = inserted.Value().changes > 0;
    if (did) {
        auto counter = m_db.raw()->Exec(
            "UPDATE comments SET like_count = like_count + 1 WHERE id = ?", comment_id);
        if (!counter) {
            transaction.Rollback();
            return fail(counter.Err().ToString());
        }
    }
    auto latest = ReadCommentLikes(m_db.raw(), comment_id);
    if (!latest) {
        transaction.Rollback();
        return fail("comment_not_found");
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    if (created != nullptr) {
        *created = did;
    }
    if (like_count != nullptr) {
        *like_count = *latest;
    }
    return true;
}

bool Dao::RemoveCommentLike(std::int64_t user_id, std::int64_t comment_id, bool* removed,
                            std::int64_t* like_count, std::string* error) {
    auto fail = [this, error](const std::string& message) {
        m_last_error = message;
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (!EnsureEngageSchema()) {
        return fail(m_last_error);
    }
    if (!ReadCommentLikes(m_db.raw(), comment_id)) {
        return fail("comment_not_found");
    }
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        return fail(begin.ToString());
    }
    auto deleted = m_db.raw()->Exec(
        "DELETE FROM comment_likes WHERE user_id = ? AND comment_id = ?", user_id,
        comment_id);
    if (!deleted) {
        transaction.Rollback();
        return fail(deleted.Err().ToString());
    }
    const bool did = deleted.Value().changes > 0;
    if (did) {
        auto counter = m_db.raw()->Exec(
            "UPDATE comments SET like_count = MAX(0, like_count - 1) WHERE id = ?",
            comment_id);
        if (!counter) {
            transaction.Rollback();
            return fail(counter.Err().ToString());
        }
    }
    auto latest = ReadCommentLikes(m_db.raw(), comment_id);
    if (!latest) {
        transaction.Rollback();
        return fail("comment_not_found");
    }
    if (auto commit = transaction.Commit()) {
        return fail(commit.ToString());
    }
    if (removed != nullptr) {
        *removed = did;
    }
    if (like_count != nullptr) {
        *like_count = *latest;
    }
    return true;
}


namespace {

// H1（幽灵直播间）：清理节流。
// 读请求走连接池并发执行，而惰性清理是一条 UPDATE（WAL 单写者）；1s 内只让
// 一个连接尝试清理，避免每个 2s 轮询都去抢写锁。写入失败（BUSY）静默忽略，
// 下次查询会重试，不影响读结果。
// G 内调用：用基座 sync::Mutex，等待时 park 而非阻塞 M。
go2cpp::sync::Mutex g_live_sweep_mutex;
// H35：改为 atomic，供无锁快路径读取（见 SweepStaleLiveSessions）。
std::atomic<std::int64_t> g_live_sweep_last_ms{0};

}  // namespace

std::int64_t Dao::SweepStaleLiveSessions(int stale_seconds) {
    // H1：默认 100 分钟（6000s）。刷新/关页/断网都不结束直播，只有主播
    // 主动结束或心跳中断超过该阈值才由查询路径惰性标记 ended。
    if (stale_seconds <= 0) stale_seconds = 6000;
    const std::int64_t now_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count();
    // 无锁快路径：1s 节流窗口内直接返回，不抢全局锁。/api/live/rooms 在并发
    // 观众场景（50 观众 ≈ 75 req/s）每次都调这里，抢锁会成为 P99 瓶颈。
    if (now_ms - g_live_sweep_last_ms.load(std::memory_order_relaxed) < 1000) {
        return 0;
    }
    std::lock_guard<go2cpp::sync::Mutex> lock(g_live_sweep_mutex);
    // 双检：拿到锁后可能已被其他请求推进过窗口。
    if (now_ms - g_live_sweep_last_ms.load(std::memory_order_relaxed) < 1000) {
        return 0;
    }
    g_live_sweep_last_ms.store(now_ms, std::memory_order_relaxed);
    // 历史行没有心跳（列默认 0）：用 started_at 兜底，保证升级后旧幽灵房也能收口。
    auto result = m_db.raw()->Exec(
        "UPDATE live_sessions "
        "SET status = 'ended', ended_at = CAST(strftime('%s','now') AS INTEGER) "
        "WHERE status = 'live' AND "
        "COALESCE(NULLIF(last_heartbeat, 0), started_at) < "
        "CAST(strftime('%s','now') AS INTEGER) - ?",
        stale_seconds);
    if (!result) {
        m_last_error = result.Err().ToString();
        return 0;
    }
    const std::int64_t changes = static_cast<std::int64_t>(result.Value().changes);
    if (changes > 0) {
        // 幽灵房被结束：清掉在线观众行，和显式 end 的行为保持一致。
        auto cleared = m_db.raw()->Exec(
            "DELETE FROM live_viewers WHERE session_id IN "
            "(SELECT id FROM live_sessions WHERE status = 'ended' AND "
            "ended_at >= CAST(strftime('%s','now') AS INTEGER) - 2)");
        if (!cleared) {
            m_last_error = cleared.Err().ToString();
        }
    }
    return changes;
}

bool Dao::HeartbeatLiveSession(std::int64_t session_id, std::int64_t host_id,
                               std::string* error) {
    auto result =
        m_db.raw()->Query("SELECT host_id, status FROM live_sessions WHERE id = ?",
                          session_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        if (error != nullptr) {
            *error = "session_not_found";
        }
        return false;
    }
    if (rows.Int64(0) != host_id) {
        if (error != nullptr) {
            *error = "not_host";
        }
        return false;
    }
    if (rows.Text(1) != "live") {
        if (error != nullptr) {
            *error = "live_ended";
        }
        return false;
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE live_sessions SET last_heartbeat = "
        "CAST(strftime('%s','now') AS INTEGER) WHERE id = ? AND status = 'live'",
        session_id);
    if (!updated) {
        m_last_error = updated.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return true;
}

std::optional<LiveSession> Dao::CreateLiveSession(std::int64_t host_id,
                                                  const std::string& title,
                                                  std::string* error) {
    auto user = m_db.raw()->Query("SELECT 1 FROM users WHERE id = ?", host_id);
    if (!user) {
        m_last_error = user.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    auto user_rows = std::move(user).Value();
    if (!user_rows.Next()) {
        if (error != nullptr) {
            *error = "user_not_found";
        }
        return std::nullopt;
    }
    // H1：先收口心跳超时的幽灵房，再判断该主播是否已有 live。
    // 写请求在 HTTP 适配层按主连接写锁（sync::Mutex）串行，这里无需额外事务；
    // 若未来放开并发写，SELECT + INSERT 需要 BEGIN IMMEDIATE 保护。
    SweepStaleLiveSessions();
    std::int64_t session_id = 0;
    {
        auto existing = m_db.raw()->Query(
            "SELECT id FROM live_sessions WHERE host_id = ? AND status = 'live' "
            "ORDER BY id DESC LIMIT 1",
            host_id);
        if (!existing) {
            m_last_error = existing.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return std::nullopt;
        }
        auto existing_rows = std::move(existing).Value();
        if (existing_rows.Next()) {
            // 复用已有直播间：连开/双击不会产生同名多场（P2）。
            session_id = existing_rows.Int64(0);
        }
    }
    if (session_id == 0) {
        auto inserted = m_db.raw()->Exec(
            "INSERT INTO live_sessions(host_id, title, status, started_at, "
            "last_heartbeat) VALUES(?, ?, 'live', "
            "CAST(strftime('%s','now') AS INTEGER), "
            "CAST(strftime('%s','now') AS INTEGER))",
            host_id, std::string(title));
        if (!inserted) {
            m_last_error = inserted.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return std::nullopt;
        }
        session_id = m_db.raw()->LastInsertRowId();
    }
    return GetLiveSession(session_id);
}

bool Dao::EndLiveSession(std::int64_t session_id, std::int64_t host_id,
                         std::string* error) {
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        m_last_error = begin.ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto updated = m_db.raw()->Exec(
        "UPDATE live_sessions SET status = 'ended', ended_at = strftime('%s','now') "
        "WHERE id = ? AND host_id = ? AND status = 'live'",
        session_id, host_id);
    if (!updated) {
        transaction.Rollback();
        m_last_error = updated.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    if (updated.Value().changes == 0) {
        transaction.Rollback();
        if (error != nullptr) {
            *error = "not_live_or_not_host";
        }
        return false;
    }
    // 结束即清空观众行：不保留历史在线，保证结束后 viewer_count 立即归零。
    auto cleared =
        m_db.raw()->Exec("DELETE FROM live_viewers WHERE session_id = ?", session_id);
    if (!cleared) {
        transaction.Rollback();
        m_last_error = cleared.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return true;
}

bool Dao::LinkLiveReplay(std::int64_t session_id, std::int64_t video_id,
                         std::string* error) {
    if (session_id <= 0 || video_id <= 0) {
        if (error != nullptr) {
            *error = "invalid_argument";
        }
        return false;
    }
    // 幂等：同场直播只保留第一次映射；重复结束/重试不会产生第二条回放。
    auto result = m_db.raw()->Exec(
        "INSERT INTO live_replays(session_id, video_id, created_at) "
        "VALUES(?, ?, strftime('%s','now')) "
        "ON CONFLICT(session_id) DO NOTHING",
        session_id, video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return true;
}

std::int64_t Dao::GetLiveReplayVideoId(std::int64_t session_id) {
    auto result = m_db.raw()->Query(
        "SELECT video_id FROM live_replays WHERE session_id = ?", session_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return 0;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return 0;
    }
    return rows.Int64(0);
}

bool Dao::JoinLiveViewer(std::int64_t session_id, std::int64_t user_id,
                         std::string* error) {
    auto result =
        m_db.raw()->Query("SELECT status FROM live_sessions WHERE id = ?", session_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        if (error != nullptr) {
            *error = "session_not_found";
        }
        return false;
    }
    if (rows.Text(0) != "live") {
        if (error != nullptr) {
            *error = "live_ended";
        }
        return false;
    }
    // 单条原子 upsert：并发 join 同一 (session,user) 由主键兜底，不会写出两行。
    auto upsert = m_db.raw()->Exec(
        "INSERT INTO live_viewers(session_id, user_id, last_seen) "
        "VALUES(?, ?, CAST(strftime('%s','now') AS INTEGER)) "
        "ON CONFLICT(session_id, user_id) DO UPDATE SET last_seen = excluded.last_seen",
        session_id, user_id);
    if (!upsert) {
        m_last_error = upsert.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    return true;
}

std::vector<LiveViewer> Dao::ListLiveViewers(std::int64_t session_id,
                                             int window_seconds, int limit) {
    std::vector<LiveViewer> viewers;
    if (window_seconds <= 0) window_seconds = 60;
    if (limit <= 0) return viewers;
    auto result = m_db.raw()->Query(
        "SELECT v.user_id, u.nickname, u.avatar_path, v.last_seen "
        "FROM live_viewers v JOIN users u ON u.id = v.user_id "
        "WHERE v.session_id = ? "
        "AND v.last_seen > CAST(strftime('%s','now') AS INTEGER) - ? "
        "ORDER BY v.last_seen DESC, v.user_id ASC LIMIT ?",
        session_id, window_seconds, limit);
    if (!result) {
        m_last_error = result.Err().ToString();
        return viewers;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        LiveViewer viewer;
        viewer.user_id = rows.Int64(0);
        viewer.nickname = rows.Text(1);
        viewer.avatar = rows.Text(2);
        viewer.last_seen = rows.Int64(3);
        viewers.push_back(std::move(viewer));
    }
    return viewers;
}

std::vector<LiveSession> Dao::ListLiveRooms(int limit) {
    std::vector<LiveSession> rooms;
    // H1 惰性清理：查询前先把心跳超时的场次标记 ended，幽灵房不再占直播 tab。
    SweepStaleLiveSessions();
    auto result = m_db.raw()->Query(
        "SELECT s.id, s.host_id, s.title, s.status, s.started_at, s.ended_at, "
        "(SELECT COUNT(*) FROM live_viewers v WHERE v.session_id = s.id AND "
        "v.last_seen > CAST(strftime('%s','now') AS INTEGER) - 60), "
        "u.nickname, u.avatar_path, "
        "(SELECT COUNT(*) FROM live_messages m WHERE m.session_id = s.id), "
        "COALESCE((SELECT r.video_id FROM live_replays r "
        "WHERE r.session_id = s.id), 0), "
        "s.last_heartbeat "
        "FROM live_sessions s JOIN users u ON u.id = s.host_id "
        "WHERE s.status = 'live' ORDER BY s.started_at DESC LIMIT ?",
        limit);
    if (!result) {
        m_last_error = result.Err().ToString();
        return rooms;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        LiveSession room;
        room.id = rows.Int64(0);
        room.host_id = rows.Int64(1);
        room.title = rows.Text(2);
        room.status = rows.Text(3);
        room.started_at = rows.Int64(4);
        room.ended_at = rows.Int64(5);
        room.viewer_count = rows.Int64(6);
        room.host_nickname = rows.Text(7);
        room.host_avatar = rows.Text(8);
        room.message_count = rows.Int64(9);
        room.replay_video_id = rows.Int64(10);
        room.last_heartbeat = rows.Int64(11);
        rooms.push_back(std::move(room));
    }
    return rooms;
}

std::optional<LiveSession> Dao::GetLiveSession(std::int64_t session_id) {
    // H1 惰性清理：深链/轮询详情同样先收口超时场次（1s 节流，见 Sweep）。
    SweepStaleLiveSessions();
    auto result = m_db.raw()->Query(
        "SELECT s.id, s.host_id, s.title, s.status, s.started_at, s.ended_at, "
        "(SELECT COUNT(*) FROM live_viewers v WHERE v.session_id = s.id AND "
        "v.last_seen > CAST(strftime('%s','now') AS INTEGER) - 60), "
        "u.nickname, u.avatar_path, "
        "(SELECT COUNT(*) FROM live_messages m WHERE m.session_id = s.id), "
        "COALESCE((SELECT r.video_id FROM live_replays r "
        "WHERE r.session_id = s.id), 0), "
        "s.last_heartbeat "
        "FROM live_sessions s JOIN users u ON u.id = s.host_id WHERE s.id = ?",
        session_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return std::nullopt;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    LiveSession room;
    room.id = rows.Int64(0);
    room.host_id = rows.Int64(1);
    room.title = rows.Text(2);
    room.status = rows.Text(3);
    room.started_at = rows.Int64(4);
    room.ended_at = rows.Int64(5);
    room.viewer_count = rows.Int64(6);
    room.host_nickname = rows.Text(7);
    room.host_avatar = rows.Text(8);
    room.message_count = rows.Int64(9);
    room.replay_video_id = rows.Int64(10);
    room.last_heartbeat = rows.Int64(11);
    return room;
}

namespace {

// L6：hidden_live_messages 懒建标记。schema.sql 与启动流程都会建表；这里再兜一层
// 「旧 schema 文件 + 旧库」的查询路径，避免 ListLiveMessages 因表不存在返回空。
// G 内调用：用基座 sync::Mutex，等待时 park 而非阻塞 M。
go2cpp::sync::Mutex g_live_hide_schema_mutex;
bool g_live_hide_schema_ready = false;

const char* kLiveHideSchema[] = {
    "CREATE TABLE IF NOT EXISTS hidden_live_messages("
    " id INTEGER PRIMARY KEY AUTOINCREMENT,"
    " message_id INTEGER NOT NULL UNIQUE REFERENCES live_messages(id) ON DELETE CASCADE,"
    " session_id INTEGER NOT NULL REFERENCES live_sessions(id) ON DELETE CASCADE,"
    " hidden_by INTEGER NOT NULL REFERENCES users(id),"
    " reason TEXT NOT NULL DEFAULT '',"
    " created_at INTEGER NOT NULL)",
    "CREATE INDEX IF NOT EXISTS idx_hidden_live_msg_session"
    " ON hidden_live_messages(session_id, message_id)",
};

}  // namespace

bool Dao::EnsureLiveHideSchema(std::string* error) {
    std::lock_guard<go2cpp::sync::Mutex> lock(g_live_hide_schema_mutex);
    if (g_live_hide_schema_ready) {
        return true;
    }
    for (const char* sql : kLiveHideSchema) {
        auto result = m_db.raw()->Exec(sql);
        if (!result) {
            m_last_error = result.Err().ToString();
            if (error != nullptr) {
                *error = m_last_error;
            }
            return false;
        }
    }
    g_live_hide_schema_ready = true;
    return true;
}

bool Dao::HideLiveMessage(std::int64_t message_id, std::int64_t admin_id,
                          std::string_view reason, bool* hidden,
                          std::string* error) {
    if (!EnsureLiveHideSchema(nullptr)) {
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    auto owner = m_db.raw()->Query(
        "SELECT session_id FROM live_messages WHERE id = ?", message_id);
    if (!owner) {
        m_last_error = owner.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    std::int64_t session_id = 0;
    {
        auto rows = std::move(owner).Value();
        if (!rows.Next()) {
            if (error != nullptr) {
                *error = "message_not_found";
            }
            return false;
        }
        session_id = rows.Int64(0);
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT OR IGNORE INTO hidden_live_messages"
        "(message_id, session_id, hidden_by, reason, created_at) "
        "VALUES(?, ?, ?, ?, strftime('%s','now'))",
        message_id, session_id, admin_id, std::string(reason));
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return false;
    }
    if (hidden != nullptr) {
        *hidden = IsLiveMessageHidden(message_id);
    }
    return true;
}

bool Dao::IsLiveMessageHidden(std::int64_t message_id) {
    if (!EnsureLiveHideSchema(nullptr)) {
        return false;
    }
    auto result = m_db.raw()->Query(
        "SELECT 1 FROM hidden_live_messages WHERE message_id = ?", message_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    auto rows = std::move(result).Value();
    return rows.Next();
}

std::vector<LiveMessage> Dao::ListLiveMessages(std::int64_t session_id,
                                               std::int64_t after_id, int limit) {
    std::vector<LiveMessage> messages;
    // L6：过滤被下架的弹幕；隐藏表在启动/首次查询时幂等补齐，旧库也能安全查询。
    if (!EnsureLiveHideSchema(nullptr)) {
        return messages;
    }
    auto result = m_db.raw()->Query(
        "SELECT m.id, m.session_id, m.user_id, m.content, m.created_at, u.nickname "
        "FROM live_messages m JOIN users u ON u.id = m.user_id "
        "WHERE m.session_id = ? AND m.id > ? "
        "AND m.id NOT IN (SELECT message_id FROM hidden_live_messages) "
        "ORDER BY m.id ASC LIMIT ?",
        session_id, after_id, limit);
    if (!result) {
        m_last_error = result.Err().ToString();
        return messages;
    }
    auto rows = std::move(result).Value();
    while (rows.Next()) {
        LiveMessage message;
        message.id = rows.Int64(0);
        message.session_id = rows.Int64(1);
        message.user_id = rows.Int64(2);
        message.content = rows.Text(3);
        message.created_at = rows.Int64(4);
        message.nickname = rows.Text(5);
        messages.push_back(std::move(message));
    }
    return messages;
}

std::optional<LiveMessage> Dao::SendLiveMessage(std::int64_t session_id,
                                                std::int64_t user_id,
                                                const std::string& content,
                                                std::string* error) {
    const auto session = GetLiveSession(session_id);
    if (!session) {
        if (error != nullptr) {
            *error = "session_not_found";
        }
        return std::nullopt;
    }
    if (session->status != "live") {
        if (error != nullptr) {
            *error = "live_ended";
        }
        return std::nullopt;
    }
    auto inserted = m_db.raw()->Exec(
        "INSERT INTO live_messages(session_id, user_id, content, created_at) "
        "VALUES(?, ?, ?, strftime('%s','now'))",
        session_id, user_id, std::string(content));
    if (!inserted) {
        m_last_error = inserted.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    const std::int64_t message_id = m_db.raw()->LastInsertRowId();
    auto back = m_db.raw()->Query(
        "SELECT m.id, m.session_id, m.user_id, m.content, m.created_at, u.nickname "
        "FROM live_messages m JOIN users u ON u.id = m.user_id WHERE m.id = ?",
        message_id);
    if (!back) {
        m_last_error = back.Err().ToString();
        if (error != nullptr) {
            *error = m_last_error;
        }
        return std::nullopt;
    }
    auto rows = std::move(back).Value();
    if (!rows.Next()) {
        return std::nullopt;
    }
    LiveMessage message;
    message.id = rows.Int64(0);
    message.session_id = rows.Int64(1);
    message.user_id = rows.Int64(2);
    message.content = rows.Text(3);
    message.created_at = rows.Int64(4);
    message.nickname = rows.Text(5);
    return message;
}

}  // namespace douyin
