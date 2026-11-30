// Go2Cpp 抖音 —— 有界转码任务队列实现（见头文件语义说明）。
#include "media/transcode_queue.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <utility>

#include "media/media_pipeline.h"

namespace douyin {
namespace {

std::uint64_t NowMs() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::string HexToken(std::uint64_t value) {
    static const char* hex = "0123456789abcdef";
    std::string out(16, '0');
    for (int i = 15; i >= 0; --i) {
        out[static_cast<std::size_t>(i)] = hex[(value >> ((15 - i) * 4)) & 0xF];
    }
    return out;
}

}  // namespace

const char* TranscodeStateName(TranscodeState state) {
    switch (state) {
        case TranscodeState::Queued: return "queued";
        case TranscodeState::Running: return "running";
        case TranscodeState::Done: return "done";
        case TranscodeState::Failed: return "failed";
        case TranscodeState::Canceled: return "canceled";
    }
    return "unknown";
}

TranscodeQueue::TranscodeQueue(Options options, Completion on_complete)
    : m_options(std::move(options)), m_on_complete(std::move(on_complete)) {
    if (m_options.workers == 0) {
        m_options.workers = 1;
    }
    if (m_options.max_queued == 0) {
        m_options.max_queued = 1;
    }
    m_stats.workers = m_options.workers;
    m_stats.max_queued = m_options.max_queued;
    m_workers.reserve(m_options.workers);
    for (std::size_t i = 0; i < m_options.workers; ++i) {
        m_workers.emplace_back([this] { WorkerLoop(); });
    }
}

TranscodeQueue::~TranscodeQueue() { Stop(); }

std::string TranscodeQueue::NextTaskId() {
    static std::atomic<std::uint64_t> counter{0};
    const std::uint64_t stamp =
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    return "tc_" + HexToken(stamp ^ (counter.fetch_add(1) * 0x9E3779B97F4A7C15ull));
}

std::string TranscodeQueue::IdempotencyId(const TranscodeJob& job) {
    if (job.idempotency_key.empty()) {
        return {};
    }
    return job.idempotency_scope + "\x1f" + job.idempotency_key;
}

TranscodeQueue::SubmitResult TranscodeQueue::Submit(TranscodeJob job) {
    std::lock_guard<std::mutex> lock(m_mutex);
    SubmitResult result;
    if (m_stopping) {
        ++m_stats.rejected;
        result.stats = m_stats;
        result.stats.running = m_running;
        result.stats.queued = m_queue.size();
        return result;
    }
    const std::string idem = IdempotencyId(job);
    if (!idem.empty()) {
        const auto hit = m_idempotency.find(idem);
        if (hit != m_idempotency.end()) {
            ++m_stats.idempotent_hits;
            result.accepted = true;
            result.idempotent_hit = true;
            result.task_id = hit->second;
            result.stats = m_stats;
            result.stats.running = m_running;
            result.stats.queued = m_queue.size();
            return result;
        }
    }
    if (m_queue.size() >= m_options.max_queued) {
        ++m_stats.rejected;
        result.stats = m_stats;
        result.stats.running = m_running;
        result.stats.queued = m_queue.size();
        return result;
    }

    job.task_id = NextTaskId();
    TranscodeTask task;
    task.task_id = job.task_id;
    task.video_id = job.video_id;
    task.state = TranscodeState::Queued;
    task.progress = 0;
    task.input_path = job.input_path;
    task.output_path = job.output_path;
    task.cover_path = job.cover_path;
    task.submitted_ms = NowMs();
    m_tasks[job.task_id] = task;
    m_task_order.push_back(job.task_id);
    m_by_video[job.video_id] = job.task_id;
    if (!idem.empty()) {
        m_idempotency[idem] = job.task_id;
        m_idempotency_order.push_back(idem);
        while (m_idempotency_order.size() > 8192) {
            m_idempotency.erase(m_idempotency_order.front());
            m_idempotency_order.pop_front();
        }
    }

    const std::string task_id = job.task_id;
    m_queue.push_back(Pending{std::move(job)});
    ++m_stats.accepted;
    result.accepted = true;
    result.task_id = task_id;
    result.stats = m_stats;
    result.stats.running = m_running;
    result.stats.queued = m_queue.size();
    m_cv.notify_one();
    return result;
}

void TranscodeQueue::WorkerLoop() {
    MediaPipeline media(m_options.ffmpeg, m_options.ffprobe, m_options.font);
    for (;;) {
        TranscodeJob job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
            if (m_stopping) {
                for (auto& pending : m_queue) {
                    auto it = m_tasks.find(pending.job.task_id);
                    if (it != m_tasks.end()) {
                        it->second.state = TranscodeState::Canceled;
                        it->second.error = "server_shutdown";
                        it->second.finished_ms = NowMs();
                        ++m_stats.canceled;
                    }
                }
                m_queue.clear();
                return;
            }
            job = std::move(m_queue.front().job);
            m_queue.pop_front();
            auto it = m_tasks.find(job.task_id);
            if (it != m_tasks.end()) {
                it->second.state = TranscodeState::Running;
                it->second.progress = 10;
                it->second.started_ms = NowMs();
            }
            ++m_running;
        }

        // 锁外执行耗时操作（ffmpeg）。
        std::string error;
        const bool ok =
            media.Transcode(job.input_path, job.output_path, job.cover_path, &error);
        TranscodeTask result;
        result.task_id = job.task_id;
        result.video_id = job.video_id;
        result.input_path = job.input_path;
        if (ok) {
            MediaProbe probe;
            std::string probe_error;
            media.Probe(job.output_path, &probe, &probe_error);
            result.duration_ms = static_cast<std::int64_t>(
                probe.duration_seconds > 0 ? probe.duration_seconds * 1000 : 5000);
            result.width = probe.width > 0 ? probe.width : 640;
            result.height = probe.height > 0 ? probe.height : 360;
            result.has_audio = probe.has_audio;
            result.audio_codec = probe.has_audio ? probe.audio_codec : "aac";
            result.output_relative =
                std::filesystem::path(job.output_path)
                    .lexically_relative(m_options.media_dir)
                    .string();
            result.cover_relative =
                std::filesystem::path(job.cover_path)
                    .lexically_relative(m_options.media_dir)
                    .string();
            if (result.output_relative.empty()) {
                result.output_relative = job.output_path;
            }
            if (result.cover_relative.empty()) {
                result.cover_relative = job.cover_path;
            }
        }

        TranscodeTask snapshot;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_running > 0) {
                --m_running;
            }
            auto it = m_tasks.find(job.task_id);
            if (it != m_tasks.end()) {
                it->second.state = ok ? TranscodeState::Done : TranscodeState::Failed;
                it->second.progress = 100;
                it->second.error = ok ? std::string() : error;
                it->second.finished_ms = NowMs();
                if (ok) {
                    it->second.output_relative = result.output_relative;
                    it->second.cover_relative = result.cover_relative;
                    it->second.duration_ms = result.duration_ms;
                    it->second.width = result.width;
                    it->second.height = result.height;
                    it->second.has_audio = result.has_audio;
                    it->second.audio_codec = result.audio_codec;
                }
                snapshot = it->second;
            }
            if (ok) {
                ++m_stats.done;
            } else {
                ++m_stats.failed;
            }
            RememberFinishedLocked(job.task_id);
        }
        // 回调在锁外：写 DB 可能慢，不能阻塞 Submit/Get。
        if (m_on_complete) {
            m_on_complete(job, snapshot);
        }
    }
}

void TranscodeQueue::RememberFinishedLocked(const std::string& task_id) {
    (void)task_id;
    if (m_task_order.size() <= m_options.max_finished_tasks) {
        return;
    }
    const std::size_t target = m_options.max_finished_tasks / 2;
    std::size_t attempts = m_task_order.size();
    while (m_task_order.size() > target && attempts > 0) {
        --attempts;
        const std::string victim = m_task_order.front();
        m_task_order.pop_front();
        const auto it = m_tasks.find(victim);
        if (it == m_tasks.end()) {
            continue;
        }
        if (it->second.state == TranscodeState::Queued ||
            it->second.state == TranscodeState::Running) {
            m_task_order.push_back(victim);  // 运行中的任务不能删，移到队尾
            continue;
        }
        const auto by_video = m_by_video.find(it->second.video_id);
        if (by_video != m_by_video.end() && by_video->second == victim) {
            m_by_video.erase(by_video);
        }
        m_tasks.erase(it);
    }
}

bool TranscodeQueue::Get(std::string_view task_id, TranscodeTask* task) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_tasks.find(std::string(task_id));
    if (it == m_tasks.end()) {
        return false;
    }
    if (task != nullptr) {
        *task = it->second;
    }
    return true;
}

bool TranscodeQueue::FindByVideo(std::int64_t video_id, TranscodeTask* task) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto mapped = m_by_video.find(video_id);
    if (mapped == m_by_video.end()) {
        return false;
    }
    const auto it = m_tasks.find(mapped->second);
    if (it == m_tasks.end()) {
        return false;
    }
    if (task != nullptr) {
        *task = it->second;
    }
    return true;
}

TranscodeQueueStats TranscodeQueue::Stats() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    TranscodeQueueStats stats = m_stats;
    stats.running = m_running;
    stats.queued = m_queue.size();
    return stats;
}

void TranscodeQueue::Stop() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) {
            return;
        }
        m_stopping = true;
    }
    m_cv.notify_all();
    for (auto& worker : m_workers) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    m_workers.clear();
}

}  // namespace douyin
