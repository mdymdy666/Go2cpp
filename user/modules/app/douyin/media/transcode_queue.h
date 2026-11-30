// Go2Cpp 抖音 —— 有界转码任务队列（S6.3）。
//
// 语义：
//   - **有界**：workers=4 并发执行；等待队列上限 max_queued=16；
//     队列满时 Submit() 返回 accepted=false，HTTP 层映射为 503 + Retry-After。
//   - **异步**：上传 handler 只做「落盘 + 建视频行 + 入队」，立即返回 202 + task_id；
//     worker 线程调用 ffmpeg 转码/抽帧，完成后通过 Completion 回调把结果写回 DB
//     （转码完成 → 标记 ready，不自动发布，保持用户「草稿 → 手动发布」流程）。
//   - **幂等**：同一 (scope, idempotency_key) 只入队一次；重复提交返回原 task_id
//     （idempotent_hit=true），不会重复转码。
//   - **进度**：阶段式（queued=0 → running=10 → 转码完成=80 → probe=95 → done=100）。
//     ffmpeg 的逐帧进度需要 `-progress` 管道解析，本轮不做，README 如实标注。
//
// 线程模型：所有任务状态由单一 mutex 保护；Completion 在锁外调用，避免慢 DB
// 阻塞 Submit/Get；Stop() 置停止标记、取消排队任务、join 全部 worker。
#pragma once

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace douyin {

enum class TranscodeState { Queued, Running, Done, Failed, Canceled };

/// @brief 状态名（JSON / 日志共用的小写标识）。
const char* TranscodeStateName(TranscodeState state);

struct TranscodeJob {
    std::string task_id;  ///< 由队列分配，Submit 时填入
    std::int64_t video_id = 0;
    std::string input_path;   ///< 绝对路径
    std::string output_path;  ///< 绝对路径
    std::string cover_path;   ///< 绝对路径
    std::string idempotency_scope = "video_transcode";
    std::string idempotency_key;
    int source_duration_seconds = 0;
};

struct TranscodeTask {
    std::string task_id;
    std::int64_t video_id = 0;
    TranscodeState state = TranscodeState::Queued;
    int progress = 0;
    std::string error;
    std::string input_path;
    std::string output_path;
    std::string cover_path;
    std::string output_relative;  ///< 相对 media_dir，写 DB 用
    std::string cover_relative;
    std::int64_t duration_ms = 0;
    int width = 0;
    int height = 0;
    bool has_audio = false;
    std::string audio_codec;
    std::uint64_t submitted_ms = 0;
    std::uint64_t started_ms = 0;
    std::uint64_t finished_ms = 0;
};

struct TranscodeQueueStats {
    std::size_t workers = 0;
    std::size_t running = 0;
    std::size_t queued = 0;
    std::size_t max_queued = 0;
    std::uint64_t accepted = 0;
    std::uint64_t done = 0;
    std::uint64_t failed = 0;
    std::uint64_t canceled = 0;
    std::uint64_t rejected = 0;
    std::uint64_t idempotent_hits = 0;
};

class TranscodeQueue final {
public:
    struct Options {
        std::size_t workers = 4;
        std::size_t max_queued = 16;
        std::size_t max_finished_tasks = 4096;  ///< 已完成任务保留上限（避免无限增长）
        std::string media_dir;
        std::string ffmpeg = "ffmpeg";
        std::string ffprobe = "ffprobe";
        std::string font =
            "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf";
    };

    /// @brief 转码完成回调（在 worker 线程、锁外调用；task 为最终快照）。
    using Completion = std::function<void(const TranscodeJob&, const TranscodeTask&)>;

    struct SubmitResult {
        bool accepted = false;
        bool idempotent_hit = false;
        std::string task_id;
        TranscodeQueueStats stats;
    };

    TranscodeQueue(Options options, Completion on_complete);
    ~TranscodeQueue();

    TranscodeQueue(const TranscodeQueue&) = delete;
    TranscodeQueue& operator=(const TranscodeQueue&) = delete;

    /// @brief 入队；队列满返回 accepted=false。线程安全。
    SubmitResult Submit(TranscodeJob job);

    /// @brief 按 task_id 查快照；找到返回 true。
    bool Get(std::string_view task_id, TranscodeTask* task) const;

    /// @brief 按 video_id 查最近一次任务快照；找到返回 true。
    bool FindByVideo(std::int64_t video_id, TranscodeTask* task) const;

    /// @brief 队列统计快照。
    TranscodeQueueStats Stats() const;

    /// @brief 停止：取消排队任务、等待运行中的任务结束、join worker。幂等。
    void Stop();

private:
    struct Pending {
        TranscodeJob job;
    };

    void WorkerLoop();
    void FinishTask(const std::string& task_id, bool ok, const std::string& error,
                    const TranscodeTask& result);
    static std::string NextTaskId();
    static std::string IdempotencyId(const TranscodeJob& job);
    void RememberFinishedLocked(const std::string& task_id);

    Options m_options;
    Completion m_on_complete;

    mutable std::mutex m_mutex;
    std::condition_variable m_cv;
    std::condition_variable m_idle_cv;
    std::deque<Pending> m_queue;
    std::unordered_map<std::string, TranscodeTask> m_tasks;
    std::deque<std::string> m_task_order;
    std::unordered_map<std::int64_t, std::string> m_by_video;
    std::unordered_map<std::string, std::string> m_idempotency;
    std::deque<std::string> m_idempotency_order;
    std::vector<std::thread> m_workers;
    std::size_t m_running = 0;
    bool m_stopping = false;
    TranscodeQueueStats m_stats;
};

}  // namespace douyin
