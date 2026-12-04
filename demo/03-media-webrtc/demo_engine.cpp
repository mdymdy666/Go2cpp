/**
 * @file demo_engine.cpp
 * @brief demo 03 场景引擎实现：槽状态机、线程调度、JSON 序列化。
 */
#include "demo_engine.hpp"

#include "json_util.hpp"
#include "scenarios.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <exception>
#include <utility>

namespace demo03 {
namespace {

/// @brief 参数值的展示格式：整数参数不带小数点，其余保留 1 位。
std::string FormatParamValue(double value, double step) {
    if (step >= 1.0 && std::abs(value - std::round(value)) < 1e-9) {
        return std::to_string(static_cast<std::int64_t>(std::llround(value)));
    }
    return FormatDouble(value, 1);
}

/// @brief 场景 key 表（与 ScenarioCatalog 必须同序）。
constexpr const char* kScenarioKeys[] = {"rtp", "srtp", "jitter", "nack", "twcc", "p2p"};

/// @brief 把一条曲线写成 JSON 数组。
void WriteSeries(JsonWriter* json, const std::vector<Series>& series) {
    json->BeginArray();
    for (const Series& line : series) {
        json->BeginObject();
        json->Key("name");
        json->String(line.name);
        json->Key("unit");
        json->String(line.unit);
        json->Key("color");
        json->String(line.color);
        json->Key("points");
        json->BeginArray();
        for (const SeriesPoint& point : line.points) {
            json->BeginObject();
            json->Key("x");
            json->Double(point.x, 3);
            json->Key("y");
            json->Double(point.y, 3);
            json->EndObject();
        }
        json->EndArray();
        json->EndObject();
    }
    json->EndArray();
}

/// @brief 把一个场景状态写成 JSON 对象。
void WriteScenario(JsonWriter* json, const ScenarioState& state) {
    json->BeginObject();
    json->Key("id");
    json->String(state.id);
    json->Key("title");
    json->String(state.title);
    json->Key("subtitle");
    json->String(state.subtitle);
    json->Key("status");
    json->String(state.status);
    json->Key("phase");
    json->String(state.phase);
    json->Key("summary");
    json->String(state.summary);
    json->Key("error");
    json->String(state.error);
    json->Key("run_id");
    json->Number(state.run_id);
    json->Key("started_at_ms");
    json->Number(state.started_at_ms);
    json->Key("finished_at_ms");
    json->Number(state.finished_at_ms);
    json->Key("duration_ms");
    json->Number(state.duration_ms);

    json->Key("inputs");
    json->BeginArray();
    for (const Metric& input : state.inputs) {
        json->BeginObject();
        json->Key("key");
        json->String(input.key);
        json->Key("label");
        json->String(input.label);
        json->Key("value");
        json->String(input.value);
        json->Key("unit");
        json->String(input.unit);
        json->Key("hint");
        json->String(input.hint);
        json->EndObject();
    }
    json->EndArray();

    json->Key("metrics");
    json->BeginArray();
    for (const Metric& metric : state.metrics) {
        json->BeginObject();
        json->Key("key");
        json->String(metric.key);
        json->Key("label");
        json->String(metric.label);
        json->Key("value");
        json->String(metric.value);
        json->Key("unit");
        json->String(metric.unit);
        json->Key("hint");
        json->String(metric.hint);
        json->EndObject();
    }
    json->EndArray();

    json->Key("series");
    WriteSeries(json, state.series);

    json->Key("log");
    json->BeginArray();
    for (const LogLine& line : state.log) {
        json->BeginObject();
        json->Key("at_ms");
        json->Number(line.at_unix_ms);
        json->Key("level");
        json->String(line.level);
        json->Key("text");
        json->String(line.text);
        json->EndObject();
    }
    json->EndArray();
    json->EndObject();
}

}  // namespace

// ---------------------------------------------------------------------------
// 场景参数定义
// ---------------------------------------------------------------------------

const std::vector<ParamSpec>& ParamsFor(std::string_view key) {
    static const std::vector<ParamSpec> kEmpty;
    static const std::map<std::string, std::vector<ParamSpec>> kParams = {
        {"rtp",
         {{"frames", "帧数", "帧", "180 帧 × 3 包 = 540 个 RTP 包", 60, 360, 180, 1},
          {"packets_per_frame", "每帧包数", "包", "每帧拆成几个 RTP 包", 1, 6, 3, 1}}},
        {"srtp",
         {{"packets", "往返包数", "包", "每包 AES-CM + HMAC-SHA1-80", 100, 800, 300, 1}}},
        {"jitter",
         {{"loss_pct", "网络丢包", "%", "确定性丢包比例", 0, 30, 8, 1},
          {"late_pct", "额外晚到", "%", "额外 +60ms 的比例", 0, 30, 10, 1},
          {"jitter_ms", "到达抖动", "ms", "到达时间 ±N ms", 0, 40, 8, 1}}},
        {"nack",
         {{"loss_pct", "原始丢包", "%", "触发 NACK 的比例", 0, 30, 8, 1},
          {"rtx_loss_pct", "RTX 丢包", "%", "重传包再次丢失的比例", 0, 50, 10, 1},
          {"rtt_ms", "往返时延", "ms", "NACK 重问周期", 20, 200, 60, 1}}},
        {"twcc",
         {{"capacity_scale_pct", "链路容量缩放", "%", "100 = 原始三段容量曲线", 50, 200, 100, 5}}},
        {"p2p",
         {{"frames", "帧数", "帧", "delta-I420 帧数", 5, 60, 25, 1},
          {"drop_pct", "UDP 丢包", "%", "真实 UDP 发送前的丢包", 0, 30, 5, 1}}},
    };
    const auto it = kParams.find(std::string(key));
    return it == kParams.end() ? kEmpty : it->second;
}

// ---------------------------------------------------------------------------
// 场景目录
// ---------------------------------------------------------------------------

const std::vector<ScenarioMeta>& ScenarioCatalog() {
    static const std::vector<ScenarioMeta> kCatalog = {
        {ScenarioId::kRtp, "rtp", "RTP / RTCP 编解码",
         "seq / timestamp / SSRC / payload，SR、RR、NACK、REMB 的生成与解析"},
        {ScenarioId::kSrtp, "srtp", "SRTP 加解密与认证",
         "AES-CM + HMAC-SHA1 加密往返，篡改 tag 必须被拒绝，重放必须被拒绝"},
        {ScenarioId::kJitter, "jitter", "Jitter Buffer 重排",
         "100ms 延迟抖动 + 8% 丢包 + 乱序到达，观察重排、迟到与丢包统计"},
        {ScenarioId::kNack, "nack", "NACK / RTX 重传",
         "接收端发现缺口 → NACK → 发送端从重传缓存命中 → 恢复率与重传字节"},
        {ScenarioId::kTwcc, "twcc", "TWCC / GCC 带宽估计",
         "接收端 TWCC 反馈 → GccCongestionController → 目标码率曲线"},
        {ScenarioId::kP2p, "p2p", "P2P 媒体经 ICE 通道",
         "A/B 两个逻辑端点，真实 UDP socket 打洞，delta-I420 编码 + SRTP 加密"},
    };
    return kCatalog;
}

int ScenarioIndex(std::string_view key) {
    const auto& catalog = ScenarioCatalog();
    for (std::size_t i = 0; i < catalog.size(); ++i) {
        if (key == catalog[i].key) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

// ---------------------------------------------------------------------------
// ScenarioSlot
// ---------------------------------------------------------------------------

ScenarioSlot::ScenarioSlot(std::string id, std::string title, std::string subtitle)
    : id_(std::move(id)), title_(std::move(title)), subtitle_(std::move(subtitle)) {
    state_.id = id_;
    state_.title = title_;
    state_.subtitle = subtitle_;
    state_.status = "idle";
    state_.phase = "尚未运行";
    state_.summary = "点击「运行」开始";
    state_.error.clear();
}

ScenarioState ScenarioSlot::Snapshot() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_;
}

bool ScenarioSlot::running() const {
    std::lock_guard<std::mutex> lock(mu_);
    return state_.status == "running";
}

void ScenarioSlot::BeginRun(std::uint64_t run_id, std::vector<Metric> inputs) {
    std::lock_guard<std::mutex> lock(mu_);
    state_.inputs = std::move(inputs);
    state_.status = "running";
    state_.run_id = run_id;
    state_.started_at_ms = NowUnixMs();
    state_.finished_at_ms = 0;
    state_.duration_ms = 0;
    state_.phase = "启动";
    state_.summary.clear();
    state_.error.clear();
    state_.metrics.clear();
    state_.series.clear();
    state_.log.clear();
}

void ScenarioSlot::SetPhase(std::string phase) {
    std::lock_guard<std::mutex> lock(mu_);
    state_.phase = std::move(phase);
}

void ScenarioSlot::Finish(std::string summary) {
    std::lock_guard<std::mutex> lock(mu_);
    state_.status = "done";
    state_.summary = std::move(summary);
    state_.finished_at_ms = NowUnixMs();
    state_.duration_ms = static_cast<std::uint64_t>(
        std::max<std::int64_t>(0, state_.finished_at_ms - state_.started_at_ms));
    state_.phase = "完成";
}

void ScenarioSlot::Fail(std::string error) {
    std::lock_guard<std::mutex> lock(mu_);
    state_.status = "error";
    state_.error = std::move(error);
    state_.finished_at_ms = NowUnixMs();
    state_.duration_ms = static_cast<std::uint64_t>(
        std::max<std::int64_t>(0, state_.finished_at_ms - state_.started_at_ms));
    state_.phase = "失败";
}

void ScenarioSlot::SetMetric(std::string key, std::string label, std::string value,
                             std::string unit, std::string hint) {
    std::lock_guard<std::mutex> lock(mu_);
    for (Metric& metric : state_.metrics) {
        if (metric.key == key) {
            metric.label = std::move(label);
            metric.value = std::move(value);
            metric.unit = std::move(unit);
            metric.hint = std::move(hint);
            return;
        }
    }
    Metric metric;
    metric.key = std::move(key);
    metric.label = std::move(label);
    metric.value = std::move(value);
    metric.unit = std::move(unit);
    metric.hint = std::move(hint);
    state_.metrics.push_back(std::move(metric));
}

void ScenarioSlot::SetSeries(std::string name, std::string unit, std::string color,
                             std::vector<SeriesPoint> points) {
    std::lock_guard<std::mutex> lock(mu_);
    for (Series& line : state_.series) {
        if (line.name == name) {
            line.unit = std::move(unit);
            line.color = std::move(color);
            line.points = std::move(points);
            return;
        }
    }
    Series line;
    line.name = std::move(name);
    line.unit = std::move(unit);
    line.color = std::move(color);
    line.points = std::move(points);
    state_.series.push_back(std::move(line));
}

void ScenarioSlot::AddSeriesPoint(std::string name, std::string unit, std::string color, double x,
                                  double y, std::size_t max_points) {
    std::lock_guard<std::mutex> lock(mu_);
    Series* target = nullptr;
    for (Series& line : state_.series) {
        if (line.name == name) {
            target = &line;
            break;
        }
    }
    if (target == nullptr) {
        Series line;
        line.name = name;
        line.unit = std::move(unit);
        line.color = std::move(color);
        state_.series.push_back(std::move(line));
        target = &state_.series.back();
    }
    if (max_points < 8) {
        max_points = 8;
    }
    if (target->points.size() >= max_points) {
        // 等距抽稀：保留一半样本，再追加新点。曲线整体形状不丢，API 体积可控。
        std::vector<SeriesPoint> compact;
        compact.reserve(max_points / 2 + 1);
        for (std::size_t i = 0; i < target->points.size(); i += 2) {
            compact.push_back(target->points[i]);
        }
        target->points = std::move(compact);
    }
    target->points.push_back(SeriesPoint{x, y});
}

void ScenarioSlot::Log(std::string level, std::string text) {
    std::lock_guard<std::mutex> lock(mu_);
    LogLine line;
    line.at_unix_ms = NowUnixMs();
    line.level = std::move(level);
    line.text = std::move(text);
    state_.log.push_back(std::move(line));
    while (state_.log.size() > kMaxLogLines) {
        state_.log.erase(state_.log.begin());
    }
}

void ScenarioSlot::Reset() {
    std::lock_guard<std::mutex> lock(mu_);
    state_ = ScenarioState{};
    state_.id = id_;
    state_.title = title_;
    state_.subtitle = subtitle_;
    state_.status = "idle";
    state_.phase = "尚未运行";
    state_.summary = "点击「运行」开始";
}

// ---------------------------------------------------------------------------
// RunContext
// ---------------------------------------------------------------------------

bool RunContext::Cancelled() const noexcept {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

void RunContext::Phase(std::string phase) const {
    if (slot != nullptr) {
        slot->SetPhase(std::move(phase));
    }
}

void RunContext::Metric(std::string key, std::string label, std::string value, std::string unit,
                        std::string hint) const {
    if (slot != nullptr) {
        slot->SetMetric(std::move(key), std::move(label), std::move(value), std::move(unit),
                        std::move(hint));
    }
}

void RunContext::Series(std::string name, std::string unit, std::string color,
                        std::vector<SeriesPoint> points) const {
    if (slot != nullptr) {
        slot->SetSeries(std::move(name), std::move(unit), std::move(color), std::move(points));
    }
}

void RunContext::Point(std::string name, std::string unit, std::string color, double x,
                       double y) const {
    if (slot != nullptr) {
        slot->AddSeriesPoint(std::move(name), std::move(unit), std::move(color), x, y);
    }
}

void RunContext::Log(std::string level, std::string text) const {
    if (slot != nullptr) {
        slot->Log(std::move(level), std::move(text));
    }
}

double RunContext::Param(std::string_view key, double fallback) const {
    const auto it = params.find(std::string(key));
    return it == params.end() ? fallback : it->second;
}

std::uint64_t RunContext::ElapsedMs() const {
    if (started_ms <= 0) {
        return 0;
    }
    const std::int64_t now = NowUnixMs();
    return static_cast<std::uint64_t>(std::max<std::int64_t>(0, now - started_ms));
}

// ---------------------------------------------------------------------------
// DemoEngine
// ---------------------------------------------------------------------------

DemoEngine::DemoEngine() : started_(std::chrono::steady_clock::now()) {
    const auto& catalog = ScenarioCatalog();
    slots_.reserve(catalog.size());
    for (const ScenarioMeta& meta : catalog) {
        slots_.push_back(std::make_unique<ScenarioSlot>(meta.key, meta.title, meta.subtitle));
    }
    for (std::atomic<bool>& flag : cancels_) {
        flag.store(false, std::memory_order_relaxed);
    }
}

DemoEngine::~DemoEngine() {
    RequestStop();
    std::lock_guard<std::mutex> lock(mu_);
    for (WorkerRecord& record : workers_) {
        if (record.thread.joinable()) {
            record.thread.join();
        }
    }
    workers_.clear();
}

void DemoEngine::RequestStop() {
    stop_all_.store(true, std::memory_order_relaxed);
    for (std::atomic<bool>& flag : cancels_) {
        flag.store(true, std::memory_order_relaxed);
    }
}

bool DemoEngine::StartRun(const std::string& key, const ParamMap& overrides) {
    const int index = ScenarioIndex(key);
    if (index < 0) {
        return false;
    }
    ScenarioSlot* slot = slots_[static_cast<std::size_t>(index)].get();

    // 先把用户输入 clamp 到 ParamSpec 范围，生成 UI/汇总表用的 inputs 快照。
    ParamMap effective;
    std::vector<Metric> inputs;
    for (const ParamSpec& spec : ParamsFor(key)) {
        double value = spec.default_value;
        const auto it = overrides.find(spec.key);
        if (it != overrides.end() && std::isfinite(it->second)) {
            value = it->second;
        }
        value = std::clamp(value, spec.min_value, spec.max_value);
        effective[spec.key] = value;
        Metric input;
        input.key = spec.key;
        input.label = spec.label;
        input.unit = spec.unit;
        input.hint = spec.hint;
        input.value = FormatParamValue(value, spec.step);
        inputs.push_back(std::move(input));
    }

    // 整个「查重 + BeginRun + 起线程 + 入表」在引擎锁内完成：两个并发的
    // POST /api/run/rtp 只有一个能拿到 running=false，另一个返回 409。
    std::lock_guard<std::mutex> lock(mu_);
    if (slot->running()) {
        return false;
    }
    // 回收已结束的线程对象，避免服务长期运行时 workers_ 无限增长。
    for (auto it = workers_.begin(); it != workers_.end();) {
        if (it->done != nullptr && it->done->load(std::memory_order_acquire)) {
            if (it->thread.joinable()) {
                it->thread.join();
            }
            it = workers_.erase(it);
        } else {
            ++it;
        }
    }

    const std::uint64_t run_id = run_seq_.fetch_add(1, std::memory_order_relaxed) + 1;
    slot->BeginRun(run_id, std::move(inputs));
    std::atomic<bool>& cancel = cancels_[static_cast<std::size_t>(index)];
    cancel.store(false, std::memory_order_relaxed);

    auto done = std::make_shared<std::atomic<bool>>(false);
    std::thread worker([this, index, run_id, slot, &cancel, done, effective]() {
        RunWorker(static_cast<ScenarioId>(index), run_id, &cancel, effective);
        done->store(true, std::memory_order_release);
    });
    workers_.push_back(WorkerRecord{std::move(worker), std::move(done)});
    return true;
}

std::size_t DemoEngine::StartAll() {
    std::size_t started = 0;
    for (const ScenarioMeta& meta : ScenarioCatalog()) {
        if (StartRun(meta.key)) {
            ++started;
        }
    }
    return started;
}

void DemoEngine::Reset() {
    RequestStop();
    {
        std::lock_guard<std::mutex> lock(mu_);
        for (WorkerRecord& record : workers_) {
            if (record.thread.joinable()) {
                record.thread.join();
            }
        }
        workers_.clear();
    }
    for (auto& slot : slots_) {
        slot->Reset();
    }
    for (std::atomic<bool>& flag : cancels_) {
        flag.store(false, std::memory_order_relaxed);
    }
    stop_all_.store(false, std::memory_order_relaxed);
}

void DemoEngine::RunWorker(ScenarioId id, std::uint64_t run_id, std::atomic<bool>* cancel,
                           ParamMap params) {
    ScenarioSlot* slot = slots_[static_cast<std::size_t>(id)].get();
    RunContext ctx;
    ctx.slot = slot;
    ctx.cancel = cancel;
    ctx.started_ms = NowUnixMs();
    ctx.params = std::move(params);
    (void)run_id;
    try {
        Dispatch(id, ctx);
        if (ctx.Cancelled()) {
            slot->Fail("运行被取消");
        }
    } catch (const std::exception& error) {
        slot->Fail(std::string("场景异常: ") + error.what());
    } catch (...) {
        slot->Fail("场景异常: 未知类型");
    }
}

void DemoEngine::Dispatch(ScenarioId id, RunContext& ctx) {
    switch (id) {
        case ScenarioId::kRtp:
            RunRtpScenario(ctx);
            break;
        case ScenarioId::kSrtp:
            RunSrtpScenario(ctx);
            break;
        case ScenarioId::kJitter:
            RunJitterScenario(ctx);
            break;
        case ScenarioId::kNack:
            RunNackScenario(ctx);
            break;
        case ScenarioId::kTwcc:
            RunTwccScenario(ctx);
            break;
        case ScenarioId::kP2p:
            RunP2pScenario(ctx);
            break;
    }
}

std::vector<ScenarioState> DemoEngine::Snapshot() const {
    std::vector<ScenarioState> out;
    out.reserve(slots_.size());
    for (const auto& slot : slots_) {
        out.push_back(slot->Snapshot());
    }
    return out;
}

bool DemoEngine::SnapshotOne(const std::string& key, ScenarioState* out) const {
    const int index = ScenarioIndex(key);
    if (index < 0 || out == nullptr) {
        return false;
    }
    *out = slots_[static_cast<std::size_t>(index)]->Snapshot();
    return true;
}

bool DemoEngine::AnyRunning() const {
    for (const auto& slot : slots_) {
        if (slot->running()) {
            return true;
        }
    }
    return false;
}

std::uint64_t DemoEngine::UptimeMs() const {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                              started_)
            .count());
}

std::string DemoEngine::StatusJson() const {
    JsonWriter json;
    json.BeginObject();
    json.Key("ok");
    json.Bool(true);
    json.Key("service");
    json.String("go2cpp-demo03-media");
    json.Key("now_ms");
    json.Number(NowUnixMs());
    json.Key("uptime_ms");
    json.Number(UptimeMs());
    json.Key("running");
    json.Bool(AnyRunning());
    json.Key("total_runs");
    json.Number(TotalRuns());
    json.Key("scenario_count");
    json.Number(static_cast<std::uint64_t>(slots_.size()));
    json.Key("scenarios");
    json.BeginArray();
    for (const auto& slot : slots_) {
        const ScenarioState state = slot->Snapshot();
        WriteScenario(&json, state);
    }
    json.EndArray();
    json.EndObject();
    return json.str();
}

std::string DemoEngine::ScenarioJson(const std::string& key) const {
    ScenarioState state;
    if (!SnapshotOne(key, &state)) {
        return {};
    }
    JsonWriter json;
    json.BeginObject();
    json.Key("ok");
    json.Bool(true);
    json.Key("now_ms");
    json.Number(NowUnixMs());
    json.Key("scenario");
    WriteScenario(&json, state);
    json.EndObject();
    return json.str();
}

std::string DemoEngine::MetaJson() const {
    JsonWriter json;
    json.BeginObject();
    json.Key("ok");
    json.Bool(true);
    json.Key("service");
    json.String("go2cpp-demo03-media");
    json.Key("title");
    json.String("Go2Cpp demo 03 · WebRTC 媒体栈");
    json.Key("port");
    json.Number(static_cast<std::uint64_t>(30303));
    json.Key("scenarios");
    json.BeginArray();
    for (const ScenarioMeta& meta : ScenarioCatalog()) {
        json.BeginObject();
        json.Key("id");
        json.String(meta.key);
        json.Key("title");
        json.String(meta.title);
        json.Key("subtitle");
        json.String(meta.subtitle);
        json.Key("params");
        json.BeginArray();
        for (const ParamSpec& spec : ParamsFor(meta.key)) {
            json.BeginObject();
            json.Key("key");
            json.String(spec.key);
            json.Key("label");
            json.String(spec.label);
            json.Key("unit");
            json.String(spec.unit);
            json.Key("hint");
            json.String(spec.hint);
            json.Key("min");
            json.Double(spec.min_value, 2);
            json.Key("max");
            json.Double(spec.max_value, 2);
            json.Key("default");
            json.Double(spec.default_value, 2);
            json.Key("step");
            json.Double(spec.step, 2);
            json.EndObject();
        }
        json.EndArray();
        json.EndObject();
    }
    json.EndArray();
    json.Key("reuse");
    json.BeginArray();
    const char* kReuse[][2] = {
        {"src/media/rtp_packet.cpp", "RtpPacketView::Parse / EncodeFixedRtpHeader"},
        {"src/media/rtcp_packet.cpp", "EncodeCompound / ParseCompound / EncodeNackRtcp"},
        {"src/media/srtp.cpp", "SrtpSession::Protect / Unprotect / SrtpReceiver"},
        {"src/media/jitter_buffer.cpp", "JitterBuffer::Push / Pop / Snapshot"},
        {"src/media/rtx.cpp", "NackGenerator::OnPacket / RtxCache::OnNack"},
        {"src/media/twcc.cpp", "TwccFeedbackBuilder / TwccSendHistory"},
        {"src/media/gcc_controller.cpp", "GccCongestionController::FeedTwcc"},
        {"src/media/pacer.cpp", "Pacer / IntervalBudget（码率闭环展示）"},
        {"src/media/codec.cpp", "CreateEncoder / CreateDecoder（delta-I420）"},
        {"src/media/frame.cpp", "VideoFrame::Checksum / 像素布局"},
    };
    for (const auto& item : kReuse) {
        json.BeginObject();
        json.Key("file");
        json.String(item[0]);
        json.Key("api");
        json.String(item[1]);
        json.EndObject();
    }
    json.EndArray();
    json.EndObject();
    return json.str();
}

}  // namespace demo03
