// Go2Cpp 抖音 —— 转码状态读写（S6.3 异步队列）。
//
// 独立实现文件：DAO 的社交域在 dao_social.cpp，本文件只处理
// video_uploads.transcode_status / transcode_error 与 videos 的媒体列更新，
// 便于审查「异步转码完成后写回」这一条路径。
#include "store/dao.h"

#include <utility>

namespace douyin {

namespace storage = go2cpp::storage;

VideoTranscodeInfo Dao::GetVideoTranscode(std::int64_t video_id) {
    VideoTranscodeInfo info;
    info.video_id = video_id;
    auto result = m_db.raw()->Query(
        "SELECT original_path, transcode_status, transcode_error "
        "FROM video_uploads WHERE video_id = ?",
        video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return info;
    }
    auto rows = std::move(result).Value();
    if (!rows.Next()) {
        info.found = false;
        return info;
    }
    info.found = true;
    info.original_path = rows.Text(0);
    info.transcode_status = rows.Text(1);
    info.transcode_error = rows.Text(2);
    return info;
}

bool Dao::UpdateVideoTranscode(std::int64_t video_id, std::string_view status,
                               std::string_view error) {
    auto result = m_db.raw()->Exec(
        "UPDATE video_uploads SET transcode_status = ?, transcode_error = ? "
        "WHERE video_id = ?",
        std::string(status), std::string(error), video_id);
    if (!result) {
        m_last_error = result.Err().ToString();
        return false;
    }
    return true;
}

bool Dao::ApplyTranscodedMedia(std::int64_t video_id, std::string_view video_path,
                               std::string_view cover_path, std::int64_t duration_ms,
                               int width, int height, bool has_audio,
                               std::string_view audio_codec) {
    storage::Transaction transaction(*m_db.raw());
    if (auto begin = transaction.Begin()) {
        m_last_error = begin.ToString();
        return false;
    }
    // 转码产物是最终时长：kind 按真实 duration_ms 重新归类，避免上传时
    // 容器头时长与转码后不一致造成标签错误。
    auto media_update = m_db.raw()->Exec(
        "UPDATE videos SET video_path = ?, cover_path = ?, duration_ms = ?, "
        "width = ?, height = ?, has_audio = ?, audio_codec = ?, kind = ? "
        "WHERE id = ?",
        std::string(video_path), std::string(cover_path), duration_ms,
        static_cast<std::int64_t>(width), static_cast<std::int64_t>(height),
        has_audio ? 1 : 0, std::string(audio_codec),
        VideoKindForDuration(duration_ms), video_id);
    if (!media_update) {
        transaction.Rollback();
        m_last_error = media_update.Err().ToString();
        return false;
    }
    auto status_update = m_db.raw()->Exec(
        "UPDATE video_uploads SET transcode_status = 'done', transcode_error = '' "
        "WHERE video_id = ?",
        video_id);
    if (!status_update) {
        transaction.Rollback();
        m_last_error = status_update.Err().ToString();
        return false;
    }
    if (auto commit = transaction.Commit()) {
        m_last_error = commit.ToString();
        return false;
    }
    return true;
}

}  // namespace douyin
