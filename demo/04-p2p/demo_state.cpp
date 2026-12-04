/**
 * @file demo_state.cpp
 * @brief demo 04 的状态仓库、worker 队列与 JSON 快照实现。
 */

#include "demo_state.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <exception>
#include <iostream>
#include <sstream>

#include "cards.hpp"
#include "go2cpp/p2p/endpoint.hpp"
#include "json_util.hpp"

namespace demo04 {
namespace {

constexpr std::size_t kMaxLogLines = 400;
constexpr std::size_t kSnapshotLogLines = 160;

}  // namespace

/**
 * @brief CardSink 的落库实现：所有写入都走 DemoState 的互斥量。
 */
class CardSinkImpl final : public CardSink {
public:
    CardSinkImpl(DemoState& state, std::string id) : m_state(state), m_id(std::move(id)) {}

    void Log(const std::string& line) override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card == nullptr) {
            return;
        }
        card->logs.push_back("[" + ClockStamp(UnixMillis()) + "] " + line);
        if (card->logs.size() > kMaxLogLines) {
            card->logs.erase(card->logs.begin(),
                             card->logs.begin() +
                                 static_cast<std::ptrdiff_t>(card->logs.size() - kMaxLogLines));
        }
        card->updated_ms = UnixMillis();
        ++card->revision;
    }

    void SetSummary(const std::string& summary) override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card == nullptr) {
            return;
        }
        card->summary = summary;
        card->updated_ms = UnixMillis();
        ++card->revision;
    }

    void Metric(const std::string& key, const std::string& value) override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card == nullptr) {
            return;
        }
        for (auto& item : card->metrics) {
            if (item.first == key) {
                item.second = value;
                card->updated_ms = UnixMillis();
                ++card->revision;
                return;
            }
        }
        card->metrics.emplace_back(key, value);
        card->updated_ms = UnixMillis();
        ++card->revision;
    }

    void SetColumns(std::vector<std::string> columns) override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card == nullptr) {
            return;
        }
        card->columns = std::move(columns);
        card->rows.clear();
        card->updated_ms = UnixMillis();
        ++card->revision;
    }

    void AddRow(std::vector<std::string> row) override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card == nullptr) {
            return;
        }
        card->rows.push_back(std::move(row));
        card->updated_ms = UnixMillis();
        ++card->revision;
    }

    void ClearRows() override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card != nullptr) {
            card->rows.clear();
            ++card->revision;
        }
    }

    void Done(const std::string& summary) override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card == nullptr) {
            return;
        }
        card->status = kStatusDone;
        card->summary = summary;
        card->error.clear();
        card->updated_ms = UnixMillis();
        ++card->revision;
    }

    void Fail(const std::string& error) override {
        std::lock_guard<std::mutex> lock(m_state.m_mutex);
        CardData* card = m_state.FindLocked(m_id);
        if (card == nullptr) {
            return;
        }
        card->status = kStatusError;
        card->error = error;
        card->summary = "失败：" + error;
        card->updated_ms = UnixMillis();
        ++card->revision;
    }

private:
    DemoState& m_state;
    std::string m_id;
};

DemoState::DemoState() {
    m_created_ms = UnixMillis();
    auto add = [this](const char* id, const char* title, const char* subtitle, const char* accent) {
        CardData card;
        card.id = id;
        card.title = title;
        card.subtitle = subtitle;
        card.accent = accent;
        m_index.emplace(card.id, m_cards.size());
        m_cards.push_back(std::move(card));
    };
    add("stun", "STUN 公网映射", "Binding Request / XOR-MAPPED-ADDRESS / 模拟 NAT 映射", "#22d3ee");
    add("candidates", "ICE 候选收集", "host / srflx / relay 三类候选与 RFC 8445 优先级", "#38bdf8");
    add("punch", "P2P 打洞", "两个 Peer 交换候选、互发 ICE 检查，验证 UDP 打洞", "#34d399");
    add("turn", "TURN 中继兜底", "Allocate / Send / Data：直连失败时经中继通信", "#a78bfa");
    add("nat", "NAT 类型探测", "四类 NAT 真实分类 + 打洞成功率对照", "#fbbf24");
    add("netinfo", "本机网络信息", "接口地址 + 生产 TCP ICE 端口只读探测", "#f472b6");
}

DemoState::~DemoState() {
    Stop();
}

void DemoState::Start() {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_started) {
        return;
    }
    m_started = true;
    m_stop = false;
    m_worker = std::thread([this]() { WorkerLoop(); });
}

void DemoState::Stop() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_started) {
            return;
        }
        m_stop = true;
    }
    m_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_started = false;
}

void DemoState::SetPort(std::uint16_t port) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_port = port;
}

std::vector<CardDescriptor> DemoState::Cards() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<CardDescriptor> result;
    result.reserve(m_cards.size());
    for (const CardData& card : m_cards) {
        result.push_back(CardDescriptor{card.id, card.title, card.subtitle, card.accent});
    }
    return result;
}

CardData* DemoState::FindLocked(const std::string& id) {
    const auto found = m_index.find(id);
    if (found == m_index.end()) {
        return nullptr;
    }
    return &m_cards[found->second];
}

bool DemoState::EnqueueLocked(const std::string& id, std::string* error) {
    CardData* card = FindLocked(id);
    if (card == nullptr) {
        if (error != nullptr) {
            *error = "未知卡片: " + id;
        }
        return false;
    }
    if (card->status == kStatusRunning) {
        if (error != nullptr) {
            *error = "卡片正在运行: " + id;
        }
        return false;
    }
    if (card->status == kStatusQueued) {
        if (error != nullptr) {
            *error = "卡片已在队列: " + id;
        }
        return false;
    }
    card->status = kStatusQueued;
    card->summary = "已排队，等待 worker";
    card->error.clear();
    card->updated_ms = UnixMillis();
    ++card->revision;
    m_queue.push_back(id);
    return true;
}

bool DemoState::RequestRun(const std::string& id, std::string* error) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!EnqueueLocked(id, error)) {
            return false;
        }
    }
    m_cv.notify_one();
    return true;
}

void DemoState::RequestRunAll() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_run_all_count;
        m_run_all_at_ms = UnixMillis();
        for (const CardData& card : m_cards) {
            if (card.status == kStatusIdle || card.status == kStatusDone ||
                card.status == kStatusError) {
                (void)EnqueueLocked(card.id, nullptr);
            }
        }
    }
    m_cv.notify_one();
}

void DemoState::Reset() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_queue.clear();
    for (CardData& card : m_cards) {
        if (card.status == kStatusRunning) {
            continue;
        }
        card.status = kStatusIdle;
        card.summary = "尚未运行";
        card.error.clear();
        card.metrics.clear();
        card.columns.clear();
        card.rows.clear();
        card.logs.clear();
        card.started_ms = 0;
        card.duration_ms = 0;
        card.updated_ms = UnixMillis();
        ++card.revision;
    }
    m_probe = PublicProbeResult{};
    m_run_all_count = 0;
    m_run_all_at_ms = 0;
    ++m_revision;
}

void DemoState::WorkerLoop() {
    for (;;) {
        std::string id;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this]() { return m_stop || !m_queue.empty(); });
            if (m_stop) {
                break;
            }
            id = m_queue.front();
            m_queue.pop_front();
            CardData* card = FindLocked(id);
            if (card == nullptr) {
                continue;
            }
            card->status = kStatusRunning;
            card->summary = "运行中…";
            card->error.clear();
            card->metrics.clear();
            card->columns.clear();
            card->rows.clear();
            card->logs.clear();
            card->started_ms = UnixMillis();
            card->duration_ms = 0;
            card->updated_ms = card->started_ms;
            ++card->revision;
            m_current = id;
        }

        std::cout << "[worker] start card=" << id << '\n';
        CardSinkImpl sink(*this, id);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (CardData* card = FindLocked(id)) {
                card->logs.push_back("[" + ClockStamp(UnixMillis()) + "] 开始执行 " + card->title);
            }
        }
        try {
            ExecuteCard(id, sink);
        } catch (const std::exception& error) {
            sink.Fail(std::string("未捕获异常: ") + error.what());
        } catch (...) {
            sink.Fail("未捕获的未知异常");
        }

        {
            std::lock_guard<std::mutex> lock(m_mutex);
            CardData* card = FindLocked(id);
            if (card != nullptr) {
                if (card->status != kStatusDone && card->status != kStatusError) {
                    card->status = kStatusDone;
                    card->summary = "完成";
                }
                const std::int64_t now = UnixMillis();
                card->duration_ms = card->started_ms > 0 ? (now - card->started_ms) : 0;
                card->updated_ms = now;
                if (card->status == kStatusDone) {
                    ++card->run_count;
                }
                ++card->revision;
            }
            m_current.clear();
            ++m_revision;
        }
        std::cout << "[worker] finish card=" << id << '\n';
    }
}

void DemoState::ExecuteCard(const std::string& id, CardSinkImpl& sink) {
    if (id == "stun") {
        RunStunCard(sink);
    } else if (id == "candidates") {
        RunCandidateCard(sink);
    } else if (id == "punch") {
        RunPunchCard(sink);
    } else if (id == "turn") {
        RunTurnCard(sink);
    } else if (id == "nat") {
        RunNatCard(sink);
    } else if (id == "netinfo") {
        RunNetinfoCard(sink);
    } else {
        sink.Fail("没有该卡片的执行器: " + id);
    }
}

bool DemoState::Busy() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_current.empty() || !m_queue.empty();
}

PublicProbeResult DemoState::RunPublicProbe() {
    PublicProbeResult result;
    result.attempted = true;
    result.timestamp = ClockStamp(UnixMillis());

    std::string resolve_error;
    const auto target =
        go2cpp::p2p::ResolveEndpoint("8.148.80.173", 30003, &resolve_error);
    if (!target.has_value()) {
        result.error = "DNS/地址解析失败: " + resolve_error;
    } else {
        const int fd = ::socket(target->family(), SOCK_STREAM, 0);
        if (fd < 0) {
            result.error = std::string("socket: ") + std::strerror(errno);
        } else {
            const int flags = ::fcntl(fd, F_GETFL, 0);
            (void)::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
            const Clock::time_point started = Clock::now();
            int rc = ::connect(fd, target->sockaddr_ptr(), target->sockaddr_length());
            if (rc != 0 && errno != EINPROGRESS) {
                result.error = std::string("connect: ") + std::strerror(errno);
            } else {
                if (rc != 0) {
                    pollfd descriptor{};
                    descriptor.fd = fd;
                    descriptor.events = POLLOUT;
                    const int ready = ::poll(&descriptor, 1, 2000);
                    if (ready == 0) {
                        result.error = "connect 超时（2000 ms）";
                    } else if (ready < 0) {
                        result.error = std::string("poll: ") + std::strerror(errno);
                    } else {
                        int socket_error = 0;
                        socklen_t length = sizeof(socket_error);
                        (void)::getsockopt(fd, SOL_SOCKET, SO_ERROR, &socket_error, &length);
                        if (socket_error != 0) {
                            result.error = std::string("connect: ") +
                                           std::strerror(socket_error);
                        }
                    }
                }
                if (result.error.empty()) {
                    result.connect_ms = MillisSince(started);
                    sockaddr_storage local{};
                    socklen_t local_length = sizeof(local);
                    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&local), &local_length) ==
                        0) {
                        result.local = go2cpp::p2p::Endpoint::FromSockaddr(
                                           reinterpret_cast<const sockaddr*>(&local),
                                           local_length)
                                           .ToString();
                    }
                    sockaddr_storage remote{};
                    socklen_t remote_length = sizeof(remote);
                    if (::getpeername(fd, reinterpret_cast<sockaddr*>(&remote),
                                      &remote_length) == 0) {
                        result.remote = go2cpp::p2p::Endpoint::FromSockaddr(
                                            reinterpret_cast<const sockaddr*>(&remote),
                                            remote_length)
                                            .ToString();
                    }
                    result.connected = true;
                    result.bytes_sent = 0;  // 只完成 TCP 握手，不写任何应用数据。
                }
            }
            ::close(fd);
        }
    }
    result.timestamp = ClockStamp(UnixMillis());

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_probe = result;
        ++m_revision;
        if (CardData* card = FindLocked("netinfo")) {
            std::ostringstream line;
            line << "公网只读探测 " << result.target << "：";
            if (result.connected) {
                line << "TCP 已连接，RTT " << Fmt(result.connect_ms) << " ms，本地 "
                     << result.local << "，对端 " << result.remote << "，发送 0 字节";
            } else {
                line << "失败（" << result.error << "）";
            }
            card->logs.push_back("[" + ClockStamp(UnixMillis()) + "] " + line.str());
            card->updated_ms = UnixMillis();
            ++card->revision;
        }
    }
    return result;
}

std::string DemoState::SnapshotJson() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    JsonWriter json;
    json.BeginObject();
    json.Key("ok");
    json.Bool(true);
    json.Key("port");
    json.Int(m_port);
    json.Key("now");
    json.String(ClockStamp(UnixMillis()));
    json.Key("uptime_ms");
    json.Int(UnixMillis() - m_created_ms);
    json.Key("revision");
    json.UInt(m_revision);
    json.Key("run_all_count");
    json.UInt(m_run_all_count);
    json.Key("run_all_at");
    json.String(m_run_all_at_ms > 0 ? ClockStamp(m_run_all_at_ms) : "");
    json.Key("current");
    json.String(m_current);
    json.Key("queue");
    json.Int(static_cast<std::int64_t>(m_queue.size()));
    json.Key("busy");
    json.Bool(!m_current.empty());

    std::size_t done = 0;
    std::size_t errors = 0;
    std::size_t running = 0;
    std::size_t queued = 0;
    for (const CardData& card : m_cards) {
        if (card.status == kStatusDone) {
            ++done;
        } else if (card.status == kStatusError) {
            ++errors;
        } else if (card.status == kStatusRunning) {
            ++running;
        } else if (card.status == kStatusQueued) {
            ++queued;
        }
    }
    json.Key("summary");
    json.BeginObject();
    json.Key("total");
    json.Int(static_cast<std::int64_t>(m_cards.size()));
    json.Key("done");
    json.Int(static_cast<std::int64_t>(done));
    json.Key("errors");
    json.Int(static_cast<std::int64_t>(errors));
    json.Key("running");
    json.Int(static_cast<std::int64_t>(running));
    json.Key("queued");
    json.Int(static_cast<std::int64_t>(queued));
    json.EndObject();

    json.Key("public_probe");
    json.BeginObject();
    json.Key("attempted");
    json.Bool(m_probe.attempted);
    json.Key("connected");
    json.Bool(m_probe.connected);
    json.Key("target");
    json.String(m_probe.target);
    json.Key("local");
    json.String(m_probe.local);
    json.Key("remote");
    json.String(m_probe.remote);
    json.Key("connect_ms");
    json.Number(m_probe.connect_ms, 3);
    json.Key("bytes_sent");
    json.UInt(m_probe.bytes_sent);
    json.Key("error");
    json.String(m_probe.error);
    json.Key("timestamp");
    json.String(m_probe.timestamp);
    json.EndObject();

    json.Key("cards");
    json.BeginArray();
    for (const CardData& card : m_cards) {
        json.BeginObject();
        json.Key("id");
        json.String(card.id);
        json.Key("title");
        json.String(card.title);
        json.Key("subtitle");
        json.String(card.subtitle);
        json.Key("accent");
        json.String(card.accent);
        json.Key("status");
        json.String(card.status);
        json.Key("summary");
        json.String(card.summary);
        json.Key("error");
        json.String(card.error);
        json.Key("revision");
        json.UInt(card.revision);
        json.Key("run_count");
        json.UInt(card.run_count);
        json.Key("started_ms");
        json.Int(card.started_ms);
        json.Key("duration_ms");
        json.Int(card.duration_ms);
        json.Key("updated_ms");
        json.Int(card.updated_ms);

        json.Key("metrics");
        json.BeginArray();
        for (const auto& metric : card.metrics) {
            json.BeginObject();
            json.Key("key");
            json.String(metric.first);
            json.Key("value");
            json.String(metric.second);
            json.EndObject();
        }
        json.EndArray();

        json.Key("columns");
        json.BeginArray();
        for (const std::string& column : card.columns) {
            json.String(column);
        }
        json.EndArray();

        json.Key("rows");
        json.BeginArray();
        for (const auto& row : card.rows) {
            json.BeginArray();
            for (const std::string& cell : row) {
                json.String(cell);
            }
            json.EndArray();
        }
        json.EndArray();

        json.Key("logs");
        json.BeginArray();
        const std::size_t begin =
            card.logs.size() > kSnapshotLogLines ? card.logs.size() - kSnapshotLogLines : 0;
        for (std::size_t i = begin; i < card.logs.size(); ++i) {
            json.String(card.logs[i]);
        }
        json.EndArray();
        json.EndObject();
    }
    json.EndArray();
    json.EndObject();
    return json.Take();
}

}  // namespace demo04
