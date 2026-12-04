#include "server/handlers.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>

#include "go2cpp/sync.hpp"
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "media/media_pipeline.h"
#include "media/transcode_queue.h"
#include "server/multipart.h"
#include "server/stream_multipart.h"
#include "server/security.h"

#if defined(DOUYIN_HAVE_BENTO_HTTP)
#include "go2cpp/network/http.hpp"
#endif

namespace douyin {

namespace {

namespace fs = std::filesystem;

/// 单分片上限 8 MiB：bento 默认 8 MiB / 本服务 32 MiB，留足余量。
constexpr std::size_t kPartBytes = 8ull * 1024 * 1024;
/// 分片上传总文件上限（500 MiB）。
constexpr std::int64_t kUploadMaxBytes = 500ll * 1024 * 1024;

/// @brief upload_id 只允许字母/数字/下划线，避免路径穿越。
bool ValidUploadId(std::string_view id) {
    if (id.size() < 3 || id.size() > 64) {
        return false;
    }
    for (const char ch : id) {
        if (!(std::isalnum(static_cast<unsigned char>(ch)) || ch == '_')) {
            return false;
        }
    }
    return true;
}

/// @brief 读 `key=value` 行格式的 meta 文件（分片上传会话）。
std::map<std::string, std::string> ReadKeyValueFile(const std::string& path) {
    std::map<std::string, std::string> out;
    std::ifstream input(path);
    std::string line;
    while (std::getline(input, line)) {
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        out[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return out;
}

http::Response Json(http::Status status, std::string body) {
    http::Response response;
    response.status = status;
    response.content_type = "application/json; charset=utf-8";
    response.body = std::move(body);
    return response;
}


/// H37：`/api/live/rooms` 短 TTL 缓存。
///
/// ## 为什么需要
/// 100 观众场景下前端每 2s 拉一次房间列表，而 `Dao::ListLiveRooms` 每次都会
/// 先执行 1s 节流的 `SweepStaleLiveSessions`（一条 WAL UPDATE）。GET 请求在
/// SQLite 写锁上忙等时会占住 GMP 的 P 线程（P=4），并发 join 写与 sweep 写
/// 撞车时 rooms 尾部延迟抬到 200-300ms。缓存命中路径零 SQL、零写锁。
///
/// ## 失效
/// - 开播 / 结束直播成功时显式 Reset（房间增删立即可见）；
/// - 兜底 TTL 默认 500ms（观众数、弹幕数最多滞后 500ms）；
/// - `DOUYIN_LIVE_ROOMS_CACHE_MS=0` 可关闭缓存（变异实验 / 排障）。
class LiveRoomsCache final {
public:
    std::string Get(int limit, std::int64_t now_ms) {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        const auto found = m_entries.find(limit);
        if (found == m_entries.end() || now_ms >= found->second.expires_ms) {
            return {};
        }
        return found->second.body;
    }

    void Put(int limit, const std::string& body, std::int64_t now_ms,
             std::int64_t ttl_ms) {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        m_entries[limit] = Entry{body, now_ms + ttl_ms};
    }

    void Reset() {
        std::lock_guard<go2cpp::sync::Mutex> lock(m_mutex);
        m_entries.clear();
    }

private:
    struct Entry {
        std::string body;
        std::int64_t expires_ms = 0;
    };
    // A 类修复：/api/live/rooms 是 G 路径，std::mutex 在竞争时会钉死 M
    // （2026-12-03 23:5x 实测：用户开播 + 多观众轮询后 30080 整体卡死，
    //  10 线程但 healthz/debug 全 000）。改用基座原语让等待者 park。
    go2cpp::sync::Mutex m_mutex;
    std::map<int, Entry> m_entries;
};

LiveRoomsCache g_live_rooms_cache;

std::int64_t SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// 缓存 TTL：默认 500ms；env=0 表示关闭（用于变异实验）。
std::int64_t LiveRoomsCacheTtlMs() {
    static const std::int64_t ttl = [] {
        const char* env = std::getenv("DOUYIN_LIVE_ROOMS_CACHE_MS");
        if (env == nullptr || *env == '\0') {
            return std::int64_t{500};
        }
        const long long value = std::strtoll(env, nullptr, 10);
        return value <= 0 ? std::int64_t{0} : static_cast<std::int64_t>(value);
    }();
    return ttl;
}

http::Response ErrorJson(http::Status status, std::string code,
                         std::string detail = {}) {
    std::string body = "{\"error\":\"" + JsonEscape(code) + "\"";
    if (!detail.empty()) {
        body += ",\"detail\":\"" + JsonEscape(detail) + "\"";
    }
    body += '}';
    return Json(status, std::move(body));
}

http::Response Unauthorized() {
    // F10/P3-1：401 文案只给用户可执行的信息；Bearer 示例属于实现细节，
    // 会被前端 toast 原样展示，普通用户不可读。
    return ErrorJson(http::Status::Unauthorized, "unauthorized", "请先登录");
}

http::Response TooMany(int retry_after) {
    http::Response response = ErrorJson(
        http::Status::TooManyRequests, "rate_limited",
        "请求过于频繁，请 " + std::to_string(retry_after) + " 秒后重试");
    response.headers["Retry-After"] = std::to_string(std::max(1, retry_after));
    return response;
}

http::Response TooManyLocked(int retry_after) {
    http::Response response = ErrorJson(
        http::Status::TooManyRequests, "account_locked",
        "密码错误次数过多，账号已锁定 " + std::to_string(retry_after) + " 秒");
    response.headers["Retry-After"] = std::to_string(std::max(1, retry_after));
    return response;
}

std::string Header(const http::Request& request, std::string_view name) {
    const auto found = request.headers.find(std::string(name));
    return found == request.headers.end() ? std::string() : found->second;
}

std::string Trim(std::string text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) {
        return {};
    }
    const auto end = text.find_last_not_of(" \t\r\n");
    return text.substr(begin, end - begin + 1);
}

std::string LowerAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

/// @brief UTF-8 码点数（不追求严格校验；非法字节按 1 个字符计）。
int Utf8Length(std::string_view text) {
    int count = 0;
    for (const char ch : text) {
        if ((static_cast<unsigned char>(ch) & 0xC0) != 0x80) {
            ++count;
        }
    }
    return count;
}

std::string EncodeUtf8(unsigned int cp) {
    std::string out;
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

/// @brief 极简 JSON 字符串字段提取（演示态，不做完整 JSON 解析）。
/// @note 支持 \" \\ \/ \b \f \n \r \t \uXXXX；嵌套对象中同名键取第一次出现。
std::string JsonField(std::string_view body, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    std::size_t pos = body.find(needle);
    if (pos == std::string_view::npos) {
        return {};
    }
    pos += needle.size();
    while (pos < body.size() && std::isspace(static_cast<unsigned char>(body[pos]))) {
        ++pos;
    }
    if (pos >= body.size() || body[pos] != ':') {
        return {};
    }
    ++pos;
    while (pos < body.size() && std::isspace(static_cast<unsigned char>(body[pos]))) {
        ++pos;
    }
    if (pos >= body.size() || body[pos] != '"') {
        return {};
    }
    ++pos;
    std::string out;
    while (pos < body.size()) {
        const char ch = body[pos++];
        if (ch == '"') {
            break;
        }
        if (ch != '\\') {
            out.push_back(ch);
            continue;
        }
        if (pos >= body.size()) {
            break;
        }
        const char esc = body[pos++];
        switch (esc) {
            case 'n': out.push_back('\n'); break;
            case 'r': out.push_back('\r'); break;
            case 't': out.push_back('\t'); break;
            case 'b': out.push_back('\b'); break;
            case 'f': out.push_back('\f'); break;
            case '/': out.push_back('/'); break;
            case '\\': out.push_back('\\'); break;
            case '"': out.push_back('"'); break;
            case 'u': {
                if (pos + 4 > body.size()) {
                    break;
                }
                unsigned int cp = 0;
                for (int i = 0; i < 4; ++i) {
                    const char hex = body[pos++];
                    cp <<= 4;
                    if (hex >= '0' && hex <= '9') cp |= static_cast<unsigned>(hex - '0');
                    else if (hex >= 'a' && hex <= 'f') cp |= static_cast<unsigned>(hex - 'a' + 10);
                    else if (hex >= 'A' && hex <= 'F') cp |= static_cast<unsigned>(hex - 'A' + 10);
                }
                // P1（H52）：JSON 的 \u 是 UTF-16 码元，emoji 等非 BMP 字符写成
                // 代理对（\uD83C\uDFAC）。逐半编码会得到 CESU-8（响应体非法 UTF-8），
                // 这里合并成单个码点；孤立代理项按 U+FFFD 替换，绝不产出非法字节。
                if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= body.size() &&
                    body[pos] == '\\' && body[pos + 1] == 'u') {
                    unsigned int low = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char hex = body[pos + 2 + i];
                        low <<= 4;
                        if (hex >= '0' && hex <= '9') low |= static_cast<unsigned>(hex - '0');
                        else if (hex >= 'a' && hex <= 'f') low |= static_cast<unsigned>(hex - 'a' + 10);
                        else if (hex >= 'A' && hex <= 'F') low |= static_cast<unsigned>(hex - 'A' + 10);
                    }
                    if (low >= 0xDC00 && low <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                        pos += 6;
                    } else {
                        cp = 0xFFFD;
                    }
                } else if (cp >= 0xD800 && cp <= 0xDFFF) {
                    cp = 0xFFFD;
                }
                out += EncodeUtf8(cp);
                break;
            }
            default: out.push_back(esc); break;
        }
    }
    return out;
}

bool JsonHasKey(std::string_view body, std::string_view key) {
    return body.find("\"" + std::string(key) + "\"") != std::string_view::npos;
}

std::int64_t JsonInt(std::string_view body, std::string_view key,
                     std::int64_t fallback = 0) {
    const std::string needle = "\"" + std::string(key) + "\"";
    std::size_t pos = body.find(needle);
    if (pos == std::string_view::npos) {
        return fallback;
    }
    pos += needle.size();
    while (pos < body.size() && std::isspace(static_cast<unsigned char>(body[pos]))) {
        ++pos;
    }
    if (pos >= body.size() || body[pos] != ':') {
        return fallback;
    }
    ++pos;
    while (pos < body.size() && std::isspace(static_cast<unsigned char>(body[pos]))) {
        ++pos;
    }
    const std::string text(body.substr(pos));
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str()) {
        return fallback;
    }
    return static_cast<std::int64_t>(value);
}

std::vector<std::string> ParseTags(std::string_view text) {
    std::vector<std::string> tags;
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const auto comma = text.find(',', begin);
        const auto stop = comma == std::string_view::npos ? text.size() : comma;
        std::string tag = Trim(std::string(text.substr(begin, stop - begin)));
        while (!tag.empty() && tag.front() == '#') {
            tag.erase(tag.begin());
        }
        if (!tag.empty() &&
            std::find(tags.begin(), tags.end(), tag) == tags.end()) {
            tags.push_back(std::move(tag));
        }
        if (comma == std::string_view::npos) {
            break;
        }
        begin = comma + 1;
    }
    return tags;
}

bool ValidAccount(std::string_view account) {
    if (account.size() < 6 || account.size() > 120) {
        return false;
    }
    const auto at = account.find('@');
    if (at != std::string_view::npos) {
        const auto dot = account.rfind('.');
        return at > 0 && at + 1 < account.size() && dot != std::string_view::npos &&
               dot > at + 1 && dot + 1 < account.size();
    }
    if (account.size() < 6 || account.size() > 20) {
        return false;
    }
    return std::all_of(account.begin(), account.end(),
                       [](char ch) { return ch >= '0' && ch <= '9'; });
}

bool ValidNickname(std::string_view nickname) {
    const int length = Utf8Length(nickname);
    if (length < 2 || length > 20) {
        return false;
    }
    return std::none_of(nickname.begin(), nickname.end(), [](char ch) {
        return static_cast<unsigned char>(ch) < 0x20;
    });
}

bool ValidTitle(std::string_view title) {
    const int length = Utf8Length(title);
    return length >= 2 && length <= 100;
}

bool SafeRelativePath(std::string_view path) {
    return path.empty() ||
           (path.front() != '/' && path.find("..") == std::string_view::npos);
}

const char* kSensitiveWords[] = {
    "色情", "裸聊", "赌博", "诈骗", "代开发票", "加微信", "办证", "枪支",
    "毒品", "暴力", "恐怖", "反动",
};

std::string SensitiveWord(std::string_view text) {
    for (const char* word : kSensitiveWords) {
        if (text.find(word) != std::string_view::npos) {
            return word;
        }
    }
    return {};
}

/// @brief 视频 JSON；author_following 由带查看者的列表（Feed）显式传入。
std::string VideoJson(const Video& video, bool favorited, bool liked = false,
                      bool author_following = false) {
    std::string json = ToJson(video);
    if (!json.empty() && json.back() == '}') {
        json.pop_back();
    }
    json += ",\"status\":\"" + JsonEscape(video.status) +
            "\",\"favorited\":" + (favorited ? "true" : "false") +
            ",\"liked\":" + (liked ? "true" : "false") +
            ",\"author_following\":" + (author_following ? "true" : "false") +
            "}";
    return json;
}

/// @brief H39：详情/评论/点赞/收藏共用的视频可见性裁决。
/// 草稿与审核中仅作者可见；私密仅作者；粉丝档需作者或已关注；其余公开。
/// 不可见时上层统一返回 404，避免通过接口探测他人的草稿/私密内容。
bool VideoVisibleToViewer(Dao& dao, const Video& video, const TokenView* auth) {
    // H56 P1-2：已删除视频对所有人不可见（含作者），避免作者借 is_author
    // 早退继续在已删视频上评论/弹幕并抬高计数。
    if (video.status == "deleted") {
        return false;
    }
    const bool is_author = auth != nullptr && auth->user_id == video.author_id;
    if (is_author) {
        return true;
    }
    if (video.status != "published") {
        return false;
    }
    const Dao::VideoVisibility visibility = dao.GetVideoVisibility(video.id);
    if (!visibility.found || visibility.visibility == "private") {
        return false;
    }
    if (visibility.visibility == "followers") {
        return auth != nullptr && dao.IsFollowing(auth->user_id, video.author_id);
    }
    return true;
}

/// @brief H56 P1-3：按查看者取视频；owner 可见自己的 private，他人/游客仍 404。
std::optional<Video> GetVideoForRequest(Dao& dao, std::int64_t video_id,
                                        const TokenView* auth) {
    return dao.GetVideoForViewer(video_id,
                                 auth != nullptr ? auth->user_id : 0);
}

/// @brief H48 合集 JSON：video_count 由 SQL 统计；cover 已回退首个视频封面。
std::string CollectionJson(const Collection& collection) {
    return "{\"id\":" + std::to_string(collection.id) +
           ",\"user_id\":" + std::to_string(collection.user_id) +
           ",\"title\":\"" + JsonEscape(collection.title) +
           "\",\"description\":\"" + JsonEscape(collection.description) +
           "\",\"cover\":\"" + JsonEscape(collection.cover) +
           "\",\"video_count\":" + std::to_string(collection.video_count) +
           ",\"created_at\":" + std::to_string(collection.created_at) +
           ",\"updated_at\":" + std::to_string(collection.updated_at) + "}";
}

std::string VideoListJson(const std::vector<Video>& items) {
    std::string body =
        "{\"count\":" + std::to_string(items.size()) + ",\"items\":[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            body += ',';
        }
        body += VideoJson(items[i], false);
    }
    body += "]}";
    return body;
}

/// @brief 观看历史项 JSON：视频字段 + 播放进度（2026-11-30 功能扩展）。
std::string WatchHistoryJson(const WatchHistoryItem& item) {
    std::string json = VideoJson(item.video, false);
    if (!json.empty() && json.back() == '}') {
        json.pop_back();
    }
    json += ",\"progress_ms\":" + std::to_string(item.progress_ms) +
            ",\"duration_ms\":" + std::to_string(item.duration_ms) +
            ",\"updated_at\":" + std::to_string(item.updated_at) + "}";
    return json;
}

/// @brief 话题页视频项 JSON（与 VideoJson 一致，保留 liked/favorited 语义）。
std::string TopicVideoJson(const Video& video) { return VideoJson(video, false); }

/* ---------------- Feed / 搜索（需求 3.x / 5.x） ---------------- */

/// @brief ASCII 大小写无关子串匹配；UTF-8 中文按字节原样比较。
bool ContainsFold(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) {
        return true;
    }
    if (needle.size() > haystack.size()) {
        return false;
    }
    return LowerAscii(haystack).find(LowerAscii(needle)) != std::string::npos;
}

/// @brief 去掉正文里的 #话题 片段（保留其余文字），供简介匹配使用（BUG-7）。
std::string StripHashtags(std::string_view text) {
    std::string out;
    bool in_tag = false;
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (in_tag) {
            if (ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r') {
                in_tag = false;
                out.push_back(' ');
            }
            continue;
        }
        if (ch == '#') {
            in_tag = true;
            continue;
        }
        out.push_back(ch);
    }
    return out;
}

/// @brief 去掉开头的 # 与空白，兼容 `#旅行` 形式的标签搜索。
std::string StripHash(std::string_view text) {
    std::size_t begin = 0;
    while (begin < text.size() &&
           (text[begin] == '#' || text[begin] == ' ' || text[begin] == '\t')) {
        ++begin;
    }
    return std::string(text.substr(begin));
}

/// @brief 解析逗号分隔 id（exclude=1,2,3）；非法项与超量项忽略。
std::set<std::int64_t> ParseIdSet(std::string_view text) {
    std::set<std::int64_t> ids;
    std::size_t begin = 0;
    while (begin < text.size() && ids.size() < 500) {
        std::size_t end = text.find(',', begin);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        const std::string token(text.substr(begin, end - begin));
        char* stop = nullptr;
        const long long value = std::strtoll(token.c_str(), &stop, 10);
        if (stop != token.c_str() && *stop == '\0' && value > 0) {
            ids.insert(static_cast<std::int64_t>(value));
        }
        begin = end + 1;
    }
    return ids;
}

/// @brief 热度 = 点赞*2 + 评论*3 + 播放/100（需求 3.2 公式）。
double VideoHeat(const Video& video) {
    return static_cast<double>(video.like_count) * 2.0 +
           static_cast<double>(video.comment_count) * 3.0 +
           static_cast<double>(video.play_count) / 100.0;
}

/// @brief 推荐排序：热度 × exp(-小时/48) × 新作者 1.5；新作 30 分钟内保底曝光。
std::vector<Video> RankRecommendVideos(const std::vector<Video>& videos,
                                       std::int64_t now) {
    std::map<std::int64_t, int> author_counts;
    for (const Video& video : videos) {
        ++author_counts[video.author_id];
    }
    struct Ranked {
        Video video;
        double score = 0.0;
    };
    std::vector<Ranked> ranked;
    ranked.reserve(videos.size());
    for (const Video& video : videos) {
        const double age_seconds =
            std::max<double>(0.0, static_cast<double>(now - video.created_at));
        const double decay = std::exp(-(age_seconds / 3600.0) / 48.0);
        const double boost = author_counts[video.author_id] < 3 ? 1.5 : 1.0;
        double score = VideoHeat(video) * decay * boost;
        // 冷启动（3.4）：刚发布的作品给 30 分钟保底曝光，避免 0 热度被永久淹没。
        if (age_seconds <= 1800.0) {
            score = std::max(score, 5000.0 * decay);
        }
        ranked.push_back(Ranked{video, score});
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const Ranked& left, const Ranked& right) {
                         if (left.score != right.score) {
                             return left.score > right.score;
                         }
                         if (left.video.created_at != right.video.created_at) {
                             return left.video.created_at > right.video.created_at;
                         }
                         return left.video.id > right.video.id;
                     });
    std::vector<Video> ordered;
    ordered.reserve(ranked.size());
    for (Ranked& item : ranked) {
        ordered.push_back(std::move(item.video));
    }
    return ordered;
}

/// @brief 9.4：过滤 viewer 双向拉黑的用户（viewer_id=0 时原样返回）。
std::vector<User> FilterBlockedUsers(Dao& dao, std::int64_t viewer_id,
                                     std::vector<User> users) {
    if (viewer_id <= 0) {
        return users;
    }
    std::vector<User> visible;
    visible.reserve(users.size());
    for (User& user : users) {
        if (!dao.IsBlocked(viewer_id, user.id)) {
            visible.push_back(std::move(user));
        }
    }
    return visible;
}

/// @brief 查询「查看者是否已关注作者」；空对象表示匿名/不需要。
using FollowingLookup = std::function<bool(std::int64_t)>;

/// @brief 视频数组 JSON（不含外层 count/items，供 Feed/搜索复用）。
std::string VideoItemsJson(const std::vector<Video>& items,
                           const FollowingLookup& following = {}) {
    std::string body = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            body += ',';
        }
        const bool followed = following && following(items[i].author_id);
        body += VideoJson(items[i], false, false, followed);
    }
    body += "]";
    return body;
}

/// @brief Feed 分页 JSON：cursor 为候选列表绝对下标，exclude 命中的 id 跳过。
std::string FeedPageJson(const std::vector<Video>& ordered, int limit,
                         std::int64_t cursor, const std::set<std::int64_t>& exclude,
                         std::string_view tab, bool degraded,
                         std::string_view ab_variant,
                         const FollowingLookup& following = {}) {
    std::size_t pos = cursor > 0 ? static_cast<std::size_t>(cursor) : 0;
    if (pos > ordered.size()) {
        pos = ordered.size();
    }
    std::size_t total = 0;
    for (const Video& video : ordered) {
        if (exclude.find(video.id) == exclude.end()) {
            ++total;
        }
    }
    std::vector<Video> page;
    while (pos < ordered.size() && page.size() < static_cast<std::size_t>(limit)) {
        const Video& video = ordered[pos];
        ++pos;
        if (exclude.find(video.id) != exclude.end()) {
            continue;
        }
        page.push_back(video);
    }
    return "{\"count\":" + std::to_string(page.size()) +
           ",\"items\":" + VideoItemsJson(page, following) +
           ",\"tab\":\"" + JsonEscape(std::string(tab)) + "\"" +
           ",\"cursor\":" + std::to_string(cursor) +
           ",\"next_cursor\":" + std::to_string(pos) +
           ",\"has_more\":" + (pos < ordered.size() ? "true" : "false") +
           ",\"total\":" + std::to_string(total) +
           ",\"degraded\":" + (degraded ? "true" : "false") +
           ",\"ab_variant\":\"" + JsonEscape(std::string(ab_variant)) + "\"}";
}

/// @brief 推荐计算异常时的降级响应：时间序 + degraded=true（需求 3.5）。
std::string FallbackFeedJson(const std::vector<Video>& items, std::string_view tab,
                             std::string_view ab_variant,
                             const FollowingLookup& following = {}) {
    return "{\"count\":" + std::to_string(items.size()) +
           ",\"items\":" + VideoItemsJson(items, following) +
           ",\"tab\":\"" + JsonEscape(std::string(tab)) + "\"" +
           ",\"cursor\":0,\"next_cursor\":0,\"has_more\":false" +
           ",\"total\":" + std::to_string(items.size()) +
           ",\"degraded\":true" +
           ",\"ab_variant\":\"" + JsonEscape(std::string(ab_variant)) + "\"}";
}

/// @brief 搜索联想项（5.3）：type=tag|user|video，text 给前端直接展示。
struct SearchSuggestionItem {
    std::string type;
    std::string text;
    std::int64_t id = 0;
};

/// @brief 标签聚合（5.2）：只统计 published 视频的播放量与视频数。
struct TagAggregate {
    std::int64_t id = 0;
    std::string name;
    std::int64_t videos = 0;
    std::int64_t plays = 0;
};

std::vector<TagAggregate> AggregateTagStats(const std::vector<Video>& videos,
                                            const std::vector<Tag>& tags) {
    std::map<std::string, TagAggregate> by_name;
    for (const Tag& tag : tags) {
        TagAggregate agg;
        agg.id = tag.id;
        agg.name = tag.name;
        by_name[tag.name] = agg;
    }
    for (const Video& video : videos) {
        for (const std::string& name : video.tags) {
            auto found = by_name.find(name);
            if (found == by_name.end()) {
                TagAggregate agg;
                agg.name = name;
                found = by_name.emplace(name, agg).first;
            }
            ++found->second.videos;
            found->second.plays += video.play_count;
        }
    }
    std::vector<TagAggregate> out;
    for (auto& pair : by_name) {
        if (pair.second.videos > 0) {
            out.push_back(pair.second);
        }
    }
    std::sort(out.begin(), out.end(),
              [](const TagAggregate& left, const TagAggregate& right) {
                  if (left.plays != right.plays) {
                      return left.plays > right.plays;
                  }
                  if (left.videos != right.videos) {
                      return left.videos > right.videos;
                  }
                  return left.name < right.name;
              });
    return out;
}

/// @brief 联想候选：标签/昵称包含匹配在前，标题前缀匹配在后，最多 limit 条。
std::vector<SearchSuggestionItem> BuildSuggestions(
    const std::vector<Video>& videos, const std::vector<User>& users,
    const std::vector<Tag>& tags, std::string_view query, std::size_t limit) {
    std::vector<SearchSuggestionItem> items;
    std::set<std::string> seen;
    for (const Tag& tag : tags) {
        if (items.size() >= limit) {
            return items;
        }
        if (!ContainsFold(tag.name, query)) {
            continue;
        }
        if (!seen.insert("tag:" + tag.name).second) {
            continue;
        }
        items.push_back(SearchSuggestionItem{"tag", tag.name, tag.id});
    }
    for (const User& user : users) {
        if (items.size() >= limit) {
            return items;
        }
        if (!ContainsFold(user.nickname, query) && !ContainsFold(user.username, query)) {
            continue;
        }
        if (!seen.insert("user:" + user.nickname).second) {
            continue;
        }
        items.push_back(SearchSuggestionItem{"user", user.nickname, user.id});
    }
    for (const Video& video : videos) {
        if (items.size() >= limit) {
            return items;
        }
        if (video.title.size() < query.size()) {
            continue;
        }
        const std::string prefix = video.title.substr(0, query.size());
        if (LowerAscii(prefix) != LowerAscii(query)) {
            continue;
        }
        if (!seen.insert("video:" + video.title).second) {
            continue;
        }
        items.push_back(SearchSuggestionItem{"video", video.title, video.id});
    }
    return items;
}

std::string SuggestionsJson(const std::vector<SearchSuggestionItem>& items) {
    std::string body = "[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            body += ',';
        }
        body += "{\"type\":\"" + JsonEscape(items[i].type) + "\",\"text\":\"" +
                JsonEscape(items[i].text) + "\",\"id\":" +
                std::to_string(items[i].id) + "}";
    }
    body += "]";
    return body;
}

/// @brief 解析 YYYY-MM-DD 为当天 00:00 UTC 的 Unix 秒（热搜 ?date= 用）。
bool ParseDateStart(std::string_view date, std::int64_t* start) {
    if (date.size() != 10 || date[4] != '-' || date[7] != '-') {
        return false;
    }
    for (std::size_t i = 0; i < date.size(); ++i) {
        if (i == 4 || i == 7) {
            continue;
        }
        if (date[i] < '0' || date[i] > '9') {
            return false;
        }
    }
    const int year = std::stoi(std::string(date.substr(0, 4)));
    const int month = std::stoi(std::string(date.substr(5, 2)));
    const int day = std::stoi(std::string(date.substr(8, 2)));
    if (year < 1970 || month < 1 || month > 12 || day < 1 || day > 31) {
        return false;
    }
    std::tm tm{};
    tm.tm_year = year - 1900;
    tm.tm_mon = month - 1;
    tm.tm_mday = day;
#if defined(_WIN32)
    // Windows CRT 没有 POSIX `timegm`；`_mkgmtime` 是 MSVC 与 MinGW(UCRT) 都
    // 提供的等价物：把 tm 解释为 UTC 并返回 time_t，失败返回 -1，语义一致。
    const std::time_t value = ::_mkgmtime(&tm);
#else
    const std::time_t value = ::timegm(&tm);
#endif
    if (value == static_cast<std::time_t>(-1)) {
        return false;
    }
    *start = static_cast<std::int64_t>(value);
    return true;
}

template <typename T>
std::string ListJson(const std::vector<T>& items) {
    std::string body =
        "{\"count\":" + std::to_string(items.size()) + ",\"items\":[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            body += ',';
        }
        body += ToJson(items[i]);
    }
    body += "]}";
    return body;
}

/// @brief H47：按 UTF-8 字符截断（避免 substr 切断中文），超长补省略号。
std::string Utf8Prefix(std::string_view text, std::size_t max_chars) {
    std::size_t chars = 0;
    std::size_t pos = 0;
    while (pos < text.size() && chars < max_chars) {
        const unsigned char lead = static_cast<unsigned char>(text[pos]);
        std::size_t width = 1;
        if ((lead & 0x80) == 0) {
            width = 1;
        } else if ((lead & 0xE0) == 0xC0) {
            width = 2;
        } else if ((lead & 0xF0) == 0xE0) {
            width = 3;
        } else if ((lead & 0xF8) == 0xF0) {
            width = 4;
        }
        if (pos + width > text.size()) {
            break;
        }
        pos += width;
        ++chars;
    }
    std::string out(text.substr(0, pos));
    if (pos < text.size()) {
        out += "…";
    }
    return out;
}

/// @brief H47：解析评论里的 @昵称（昵称来自 users.nickname，最长 20 字）。
/// @note 按昵称长度降序做最长前缀匹配，避免 `@小食` 抢先命中 `@山野小食光`；
///       匹配不到用户的 @ 保持纯文本（不报错）。
std::vector<std::int64_t> ParseMentionUserIds(std::string_view content,
                                              const std::vector<User>& users) {
    std::vector<std::pair<std::string, std::int64_t>> names;
    names.reserve(users.size());
    for (const User& user : users) {
        if (!user.nickname.empty() && user.id > 0) {
            names.emplace_back(user.nickname, user.id);
        }
    }
    std::sort(names.begin(), names.end(),
              [](const auto& left, const auto& right) {
                  return left.first.size() > right.first.size();
              });
    std::vector<std::int64_t> ids;
    std::size_t pos = 0;
    while (pos < content.size()) {
        if (content[pos] != '@') {
            ++pos;
            continue;
        }
        bool matched = false;
        for (const auto& name_id : names) {
            const std::string& name = name_id.first;
            if (content.compare(pos + 1, name.size(), name) == 0) {
                const std::int64_t id = name_id.second;
                if (std::find(ids.begin(), ids.end(), id) == ids.end()) {
                    ids.push_back(id);
                }
                pos += 1 + name.size();
                matched = true;
                break;
            }
        }
        if (!matched) {
            ++pos;
        }
    }
    return ids;
}

std::int64_t QueryInt(const http::Request& request, std::string_view key,
                      std::int64_t fallback) {
    const std::string text = request.query_value(key);
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0' || value < 0) {
        return fallback;
    }
    return static_cast<std::int64_t>(value);
}

std::int64_t ParamInt(const PathParams& params, std::string_view key) {
    const auto found = params.find(std::string(key));
    if (found == params.end()) {
        return 0;
    }
    return std::strtoll(found->second.c_str(), nullptr, 10);
}

std::string ClientKey(const http::Request& request) {
    return AuthService::ClientKey(Header(request, "x-forwarded-for"));
}

// ---------------- 社交扩展（2.6 / 6.x / 9.x）辅助 ----------------

/// @brief 管理员账号白名单：统一走 security::IsAdminUsername（DOUYIN_ADMIN_USERS）。
bool IsAdminAccount(std::string_view username) {
    return IsAdminUsername(username);
}

/// @brief 当前用户是否管理员（查 users.username 后比对白名单）。
bool IsAdmin(Dao& dao, std::int64_t user_id) {
    const auto user = dao.GetUser(user_id);
    return user && IsAdminAccount(user->username);
}

/// @brief 字符串数组提取（只支持字符串数组，如 ["a","b"]）。
std::vector<std::string> JsonStringArray(std::string_view body, std::string_view key) {
    std::vector<std::string> out;
    const std::string needle = "\"" + std::string(key) + "\"";
    auto pos = body.find(needle);
    if (pos == std::string_view::npos) {
        return out;
    }
    pos = body.find('[', pos + needle.size());
    if (pos == std::string_view::npos) {
        return out;
    }
    const auto end = body.find(']', pos);
    if (end == std::string_view::npos) {
        return out;
    }
    std::size_t index = pos + 1;
    while (index < end) {
        if (body[index] != '"') {
            ++index;
            continue;
        }
        std::string value;
        ++index;
        while (index < end && body[index] != '"') {
            if (body[index] == '\\' && index + 1 < end) {
                ++index;
            }
            value.push_back(body[index]);
            ++index;
        }
        if (index < end) {
            ++index;
        }
        value = Trim(value);
        while (!value.empty() && value.front() == '#') {
            value.erase(value.begin());
        }
        if (!value.empty()) {
            out.push_back(value);
        }
        if (out.size() >= 10) {
            break;
        }
    }
    return out;
}

bool ValidClock(std::string_view text) {
    if (text.size() != 5 || text[2] != ':') {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (i == 2) {
            continue;
        }
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) {
            return false;
        }
    }
    const int hour = (text[0] - '0') * 10 + (text[1] - '0');
    const int minute = (text[3] - '0') * 10 + (text[4] - '0');
    return hour < 24 && minute < 60;
}

const char* kReviewReasonTemplates[] = {
    "色情低俗", "暴力血腥", "侵权抄袭", "垃圾广告", "违法违规", "其他",
};

std::string ReportReasonLabel(std::string_view reason) {
    if (reason == "porn") return "色情低俗";
    if (reason == "violence") return "暴力血腥";
    if (reason == "infringement") return "侵权抄袭";
    if (reason == "spam") return "垃圾广告";
    return std::string(reason);
}

std::string DirectMessageJson(const DirectMessage& message) {
    return "{\"id\":" + std::to_string(message.id) +
           ",\"from_user_id\":" + std::to_string(message.from_user_id) +
           ",\"to_user_id\":" + std::to_string(message.to_user_id) +
           ",\"from\":\"" + JsonEscape(message.from_nickname) +
           "\",\"to\":\"" + JsonEscape(message.to_nickname) +
           "\",\"content\":\"" + JsonEscape(message.content) +
           "\",\"is_read\":" + (message.is_read ? "true" : "false") +
           ",\"created_at\":" + std::to_string(message.created_at) + "}";
}

/// @brief G1：shell 单引号转义（与 media/media_pipeline.cpp 同款，供 popen 调 ffmpeg）。
std::string ReplayShellQuote(const std::string& value) {
    std::string out = "'";
    for (const char ch : value) {
        if (ch == '\'') {
            out += "'\\''";
        } else {
            out += ch;
        }
    }
    out += '\'';
    return out;
}

/// @brief 同步执行 argv（ffmpeg concat/remux）；失败时把输出尾部写 error。
bool RunReplayCommand(const std::vector<std::string>& argv, std::string* error) {
    std::string command;
    for (const auto& part : argv) {
        if (!command.empty()) {
            command += ' ';
        }
        command += ReplayShellQuote(part);
    }
    command += " 2>&1";
    FILE* pipe = popen(command.c_str(), "r");
    if (pipe == nullptr) {
        if (error != nullptr) {
            *error = "popen 失败";
        }
        return false;
    }
    std::string output;
    std::array<char, 512> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
        output += buffer.data();
    }
    const int status = pclose(pipe);
    if (status != 0) {
        if (error != nullptr) {
            *error = "命令失败(status=" + std::to_string(status) + "): " +
                     output.substr(0, 300);
        }
        return false;
    }
    return true;
}

/// @brief G1：MediaMTX recordPath（.../%path/%s）的 %path 展开目录。
/// 当前前端 WHIP/HLS 固定推 live/demo，所以 demo 目录是主路径；房间级目录
/// live/<session_id> 保留给「按房间推流」的未来形态，两者都找不到才算无录像。
std::vector<std::string> ReplayRecordDirs(const std::string& data_dir,
                                          std::int64_t session_id) {
    std::vector<std::string> dirs;
    dirs.push_back(data_dir + "/media/replays/live/demo");
    if (session_id > 0) {
        dirs.push_back(data_dir + "/media/replays/live/" + std::to_string(session_id));
    }
    return dirs;
}

/// @brief 收集一场直播的录制分段：开播后（容忍 2s 时钟抖动）写入的非空 .mp4，
/// 按文件名升序（MediaMTX 用 %s 秒级时间戳命名，字典序即时间序）。
/// 窗口收紧到 +2s 是为了排除上一场直播在同一 live/demo 目录留下的旧分段：
/// 旧文件 mtime 早于本场 started_at，必须丢掉，否则会把上一场拼进本场回放。
std::vector<std::string> CollectReplaySegments(const std::string& dir,
                                               std::int64_t started_at) {
    std::vector<std::string> segments;
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        return segments;
    }
    const std::time_t now = std::time(nullptr);
    const long long max_age =
        static_cast<long long>(now >= started_at ? now - started_at : 0) + 2;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (ec) {
            break;
        }
        std::error_code file_ec;
        if (!entry.is_regular_file(file_ec) || file_ec) {
            continue;
        }
        if (entry.path().extension() != ".mp4") {
            continue;
        }
        if (entry.file_size(file_ec) <= 0 || file_ec) {
            continue;
        }
        const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                             fs::file_time_type::clock::now() -
                             entry.last_write_time(file_ec))
                             .count();
        if (file_ec || age > max_age) {
            continue;
        }
        segments.push_back(entry.path().string());
    }
    std::sort(segments.begin(), segments.end());
    return segments;
}

/// @brief G1：把 MediaMTX 的 fmp4 分段合并成可播回放（-c copy + faststart）并插入 videos。
/// @return 回放 videos.id；0 = 没有录制/太短/生成失败（error 带原因）。
std::int64_t GenerateLiveReplay(Dao& dao, const std::string& data_dir,
                                const LiveSession& session, std::string* error) {
    auto fail = [error](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return static_cast<std::int64_t>(0);
    };
    const std::int64_t existing = dao.GetLiveReplayVideoId(session.id);
    if (existing > 0) {
        return existing;
    }

    std::vector<std::string> candidates;
    for (const std::string& dir : ReplayRecordDirs(data_dir, session.id)) {
        candidates = CollectReplaySegments(dir, session.started_at);
        if (!candidates.empty()) {
            break;
        }
    }
    if (candidates.empty()) {
        return fail("no_recording");
    }

    // 逐段 ffprobe：MediaMTX 停止推流时最后一段可能只有半秒，太短/损坏的段直接跳过。
    MediaPipeline media;
    std::vector<std::string> segments;
    for (const std::string& path : candidates) {
        MediaProbe probe;
        std::string probe_error;
        if (!media.Probe(path, &probe, &probe_error)) {
            continue;
        }
        if (probe.duration_seconds < 0.05) {
            continue;
        }
        segments.push_back(path);
    }
    if (segments.empty()) {
        return fail("no_playable_segment");
    }

    const std::int64_t epoch = static_cast<std::int64_t>(std::time(nullptr));
    const std::string stem =
        "replay_" + std::to_string(session.id) + "_" + std::to_string(epoch);
    const std::string videos_dir = data_dir + "/media/videos";
    const std::string covers_dir = data_dir + "/media/covers";
    std::error_code ec;
    fs::create_directories(videos_dir, ec);
    fs::create_directories(covers_dir, ec);
    const std::string output = videos_dir + "/" + stem + ".mp4";
    const std::string cover = covers_dir + "/" + stem + ".jpg";

    if (segments.size() == 1) {
        const std::vector<std::string> argv = {
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-i", segments.front(), "-c", "copy", "-movflags", "+faststart", output};
        if (!RunReplayCommand(argv, error)) {
            return 0;
        }
    } else {
        const std::string list_path =
            data_dir + "/media/replays/.concat_" + stem + ".txt";
        {
            std::ofstream list(list_path);
            if (!list) {
                return fail("concat_list_failed");
            }
            for (const std::string& path : segments) {
                list << "file '" << path << "'\n";
            }
        }
        const std::vector<std::string> argv = {
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-f", "concat", "-safe", "0", "-i", list_path,
            "-c", "copy", "-movflags", "+faststart", output};
        const bool ok = RunReplayCommand(argv, error);
        fs::remove(list_path, ec);
        if (!ok) {
            return 0;
        }
    }

    MediaProbe out_probe;
    std::string probe_error;
    if (!media.Probe(output, &out_probe, &probe_error)) {
        fs::remove(output, ec);
        return fail("probe_output_failed: " + probe_error);
    }
    const std::int64_t duration_ms =
        static_cast<std::int64_t>(out_probe.duration_seconds * 1000.0);
    // 需求：时长 < 2s 视为太短，不生成回放（避免误点结束产生 0 秒垃圾条目）。
    if (duration_ms < 2000) {
        fs::remove(output, ec);
        return fail("too_short");
    }
    if (!media.ExtractCover(output, cover, 0.1, error)) {
        fs::remove(output, ec);
        return 0;
    }

    NewVideo input;
    input.author_id = session.host_id;
    input.title = "直播回放：" + session.title;
    input.description = "直播回放";
    input.video_path = "media/videos/" + stem + ".mp4";
    input.cover_path = "media/covers/" + stem + ".jpg";
    input.duration_ms = duration_ms;
    input.kind = "replay";
    input.width = out_probe.width > 0 ? out_probe.width : 640;
    input.height = out_probe.height > 0 ? out_probe.height : 360;
    input.has_audio = out_probe.has_audio;
    input.audio_codec = (out_probe.has_audio && !out_probe.audio_codec.empty())
                            ? out_probe.audio_codec
                            : "aac";
    input.status = "published";
    input.transcode_status = "done";
    input.original_path = input.video_path;

    std::string create_error;
    const auto video = dao.CreateVideo(input, &create_error);
    if (!video) {
        fs::remove(output, ec);
        fs::remove(cover, ec);
        return fail("create_video_failed: " + create_error);
    }
    std::string link_error;
    if (!dao.LinkLiveReplay(session.id, video->id, &link_error)) {
        // 视频已落库（主页可见），保留文件与记录，只是结束页拿不到 replay_id。
        return fail("link_replay_failed: " + link_error);
    }
    return video->id;
}

/// H11：在线人数 = 60s 活跃观众 + 主播本人。
/// live_viewers 只记录观众 join（60s 窗口）；主播不算观众、也不写 join。
/// 展示层统一 +1，让列表页 / 房间详情 / join 响应 / viewers 响应四个出口一致，
/// 且主播不受「60s 无 join 就掉线」影响（主播在线由 10s 心跳维持）。
std::int64_t LiveOnlineCount(const LiveSession& session) {
    return session.status == "live" ? session.viewer_count + 1
                                      : session.viewer_count;
}

std::string LiveSessionJson(const LiveSession& session) {
    return "{\"id\":" + std::to_string(session.id) +
           ",\"host_id\":" + std::to_string(session.host_id) +
           ",\"host\":\"" + JsonEscape(session.host_nickname) + "\"" +
           ",\"host_avatar\":\"" + JsonEscape(session.host_avatar) + "\"" +
           ",\"title\":\"" + JsonEscape(session.title) + "\"" +
           ",\"status\":\"" + JsonEscape(session.status) + "\"" +
           ",\"started_at\":" + std::to_string(session.started_at) +
           ",\"ended_at\":" + std::to_string(session.ended_at) +
           ",\"viewer_count\":" + std::to_string(LiveOnlineCount(session)) +
           ",\"message_count\":" + std::to_string(session.message_count) +
           ",\"replay_id\":" + std::to_string(session.replay_video_id) + "}";
}

std::string LiveViewerJson(const LiveViewer& viewer) {
    return "{\"user_id\":" + std::to_string(viewer.user_id) +
           ",\"nickname\":\"" + JsonEscape(viewer.nickname) +
           "\",\"avatar\":\"" + JsonEscape(viewer.avatar) +
           "\",\"last_seen\":" + std::to_string(viewer.last_seen) + "}";
}

std::string LiveMessageJson(const LiveMessage& message) {
    return "{\"id\":" + std::to_string(message.id) +
           ",\"session_id\":" + std::to_string(message.session_id) +
           ",\"user_id\":" + std::to_string(message.user_id) +
           ",\"user\":\"" + JsonEscape(message.nickname) + "\"" +
           ",\"content\":\"" + JsonEscape(message.content) + "\"" +
           ",\"created_at\":" + std::to_string(message.created_at) + "}";
}

/// @brief H45 视频弹幕 JSON：time_ms 是视频内时间点，前端按 currentTime 匹配。
std::string DanmakuJson(const Danmaku& item) {
    return "{\"id\":" + std::to_string(item.id) +
           ",\"video_id\":" + std::to_string(item.video_id) +
           ",\"user_id\":" + std::to_string(item.user_id) +
           ",\"user\":\"" + JsonEscape(item.nickname) + "\"" +
           ",\"content\":\"" + JsonEscape(item.content) + "\"" +
           ",\"time_ms\":" + std::to_string(item.time_ms) +
           ",\"color\":\"" + JsonEscape(item.color) + "\"" +
           ",\"created_at\":" + std::to_string(item.created_at) + "}";
}

std::string ConversationJson(const Conversation& conversation) {
    return "{\"user_id\":" + std::to_string(conversation.user_id) +
           ",\"nickname\":\"" + JsonEscape(conversation.nickname) +
           "\",\"avatar\":\"" + JsonEscape(conversation.avatar_path) +
           "\",\"last_message\":\"" + JsonEscape(conversation.last_message) +
           "\",\"last_at\":" + std::to_string(conversation.last_at) +
           ",\"unread\":" + std::to_string(conversation.unread) + "}";
}

std::string ReviewItemJson(const ReviewItem& item) {
    return "{\"id\":" + std::to_string(item.id) +
           ",\"target_type\":\"" + JsonEscape(item.target_type) +
           "\",\"target_id\":" + std::to_string(item.target_id) +
           ",\"status\":\"" + JsonEscape(item.status) +
           "\",\"reason\":\"" + JsonEscape(item.reason) +
           "\",\"title\":\"" + JsonEscape(item.target_title) +
           "\",\"content\":\"" + JsonEscape(item.target_content) +
           "\",\"author_id\":" + std::to_string(item.author_id) +
           ",\"author\":\"" + JsonEscape(item.author_nickname) +
           "\",\"created_at\":" + std::to_string(item.created_at) +
           ",\"reviewed_at\":" + std::to_string(item.reviewed_at) + "}";
}

std::string ReportJson(const Report& report) {
    return "{\"id\":" + std::to_string(report.id) +
           ",\"receipt\":\"R-" + std::to_string(report.id) +
           "\",\"reporter_id\":" + std::to_string(report.reporter_id) +
           ",\"reporter\":\"" + JsonEscape(report.reporter_nickname) +
           "\",\"target_type\":\"" + JsonEscape(report.target_type) +
           "\",\"target_id\":" + std::to_string(report.target_id) +
           ",\"reason\":\"" + JsonEscape(report.reason) +
           "\",\"reason_label\":\"" + JsonEscape(ReportReasonLabel(report.reason)) +
           "\",\"detail\":\"" + JsonEscape(report.detail) +
           "\",\"status\":\"" + JsonEscape(report.status) +
           "\",\"handle_note\":\"" + JsonEscape(report.handle_note) +
           "\",\"handled_by\":" + std::to_string(report.handled_by) +
           ",\"created_at\":" + std::to_string(report.created_at) +
           ",\"handled_at\":" + std::to_string(report.handled_at) +
           ",\"due_at\":" + std::to_string(report.due_at) + "}";
}

std::string NotificationSettingsJson(const NotificationSettings& settings) {
    return "{\"dnd_enabled\":" + std::string(settings.dnd_enabled ? "true" : "false") +
           ",\"dnd_start\":\"" + JsonEscape(settings.dnd_start) +
           "\",\"dnd_end\":\"" + JsonEscape(settings.dnd_end) +
           "\",\"updated_at\":" + std::to_string(settings.updated_at) +
           ",\"push_channel\":\"none\"}";
}

std::string TeenModeJson(const TeenModeSettings& settings) {
    return "{\"enabled\":" + std::string(settings.enabled ? "true" : "false") +
           ",\"daily_limit_minutes\":" +
           std::to_string(settings.daily_limit_minutes) +
           ",\"content_filter\":\"" +
           (settings.enabled ? "enabled" : "disabled") +
           "\",\"filter_mode\":\"placeholder\",\"updated_at\":" +
           std::to_string(settings.updated_at) +
           ",\"note\":\"内容过滤为占位实现（过滤敏感词评论）\"}";
}

// ---------------- 本轮（C）：账号安全 / 隐私 / 运营 辅助 ----------------

/// @brief 取 JSON 布尔字段（true/false/1/0/带引号的值），缺省返回 fallback。
/// @note 名字带 C 前缀：与并行 agent 在匿名命名空间的 JsonBool 区分，避免重定义。
bool CJsonBool(std::string_view body, std::string_view key, bool fallback) {
    const std::string needle = "\"" + std::string(key) + "\"";
    std::size_t pos = body.find(needle);
    if (pos == std::string_view::npos) {
        return fallback;
    }
    pos += needle.size();
    while (pos < body.size() && std::isspace(static_cast<unsigned char>(body[pos]))) {
        ++pos;
    }
    if (pos >= body.size() || body[pos] != ':') {
        return fallback;
    }
    ++pos;
    while (pos < body.size() && std::isspace(static_cast<unsigned char>(body[pos]))) {
        ++pos;
    }
    if (body.compare(pos, 4, "true") == 0 || body.compare(pos, 1, "1") == 0) {
        return true;
    }
    if (body.compare(pos, 5, "false") == 0 || body.compare(pos, 1, "0") == 0) {
        return false;
    }
    if (pos < body.size() && body[pos] == '"') {
        return body.compare(pos + 1, 4, "true") == 0;
    }
    return fallback;
}

/// @brief 密码长度约束（与注册一致：6–72）。
bool ValidPassword(std::string_view password) {
    return password.size() >= 6 && password.size() <= 72;
}

/// @brief 埋点事件白名单（10.3：曝光/点击/播放/完播/互动）。
bool ValidEventName(std::string_view name) {
    static const char* kEvents[] = {"expose",  "click",   "play",   "complete",
                                    "like",    "comment", "share",  "follow",
                                    "favorite", "search", "login",  "logout"};
    for (const char* item : kEvents) {
        if (name == item) {
            return true;
        }
    }
    return false;
}

/// @brief FNV-1a 稳定哈希（A/B 分桶必须跨进程一致，不能用 std::hash）。
std::uint64_t StableHash(std::string_view text) {
    std::uint64_t hash = 1469598103934665603ull;
    for (const char ch : text) {
        hash ^= static_cast<unsigned char>(ch);
        hash *= 1099511628211ull;
    }
    return hash;
}

/// @brief A/B 分配（feed_rank_v1）：bucket>=50 为 treatment。
struct AbVariant {
    std::string variant;
    std::int64_t bucket = 0;
    std::string user_key;
};

/// @brief 与 /api/ab/variant 共用同一分桶算法，保证两处结论一致。
AbVariant AssignAbVariant(std::string_view user_key) {
    const std::uint64_t bucket =
        StableHash("douyin_feed_rank_v1:" + std::string(user_key)) % 100;
    return AbVariant{bucket >= 50 ? "treatment" : "control",
                     static_cast<std::int64_t>(bucket),
                     std::string(user_key)};
}

/// @brief 读取并夹紧 limit（1..max_value）。
int LimitOf(const http::Request& request, int fallback, int max_value) {
    const std::int64_t value = QueryInt(request, "limit", fallback);
    if (value <= 0) {
        return fallback;
    }
    return static_cast<int>(std::min<std::int64_t>(value, max_value));
}

/// @brief 搜索分页区间。
/// @details P3-9：搜索页没有「加载更多」，关键词搜索一次性返回全部命中
///          （单次上限 50 条），让响应里的 total 与 items 条数一致，避免 UI 同时
///          显示「30 条 · 共 37 条」两个对不上的数字；browse（随便看看）保持 limit。
struct SearchRange {
    std::size_t start = 0;
    std::size_t stop = 0;
};

SearchRange SearchPageRange(std::size_t offset, int limit, std::size_t total,
                            bool browse) {
    constexpr std::size_t kMaxPage = 50;
    std::size_t wanted = static_cast<std::size_t>(limit > 0 ? limit : 20);
    if (!browse) {
        wanted = std::max(wanted, total);
    }
    wanted = std::min(wanted, kMaxPage);
    SearchRange range;
    range.start = std::min(offset, total);
    range.stop = std::min(range.start + wanted, total);
    return range;
}

std::string PrivacyJson(const Dao::PrivacySettings& privacy) {
    return std::string("{\"likes_visible\":") +
           (privacy.likes_visible ? "true" : "false") +
           ",\"default_visibility\":\"" + JsonEscape(privacy.default_visibility) +
           "\"}";
}

std::string UserVideoJson(const Dao::UserVideoRow& row) {
    std::string json = ToJson(row.video);
    if (!json.empty() && json.back() == '}') {
        json.pop_back();
    }
    json += ",\"pinned\":" + std::string(row.pinned ? "true" : "false") +
            ",\"visibility\":\"" + JsonEscape(row.visibility) + "\"}";
    return json;
}

/// @brief H40 草稿箱项：视频字段 + 转码状态/失败原因（作者本人可见）。
std::string DraftVideoJson(const Dao::DraftVideoRow& row) {
    std::string json = VideoJson(row.video, false);
    if (!json.empty() && json.back() == '}') {
        json.pop_back();
    }
    json += ",\"transcode_status\":\"" + JsonEscape(row.transcode_status) +
            "\",\"transcode_error\":\"" + JsonEscape(row.transcode_error) + "\"}";
    return json;
}

std::string AdminUserJson(const Dao::AdminUserRow& row) {
    std::string json = ToJson(row.user);
    if (!json.empty() && json.back() == '}') {
        json.pop_back();
    }
    json += ",\"video_count\":" + std::to_string(row.video_count) +
            ",\"follower_count\":" + std::to_string(row.follower_count) + "}";
    return json;
}

std::string AdminVideoJson(const Dao::AdminVideoRow& row) {
    std::string json = ToJson(row.video);
    if (!json.empty() && json.back() == '}') {
        json.pop_back();
    }
    json += ",\"taken_down\":" + std::string(row.taken_down ? "true" : "false") +
            ",\"visibility\":\"" + JsonEscape(row.visibility) + "\"}";
    return json;
}

std::string AuditJson(const Dao::AuditLog& log) {
    return "{\"id\":" + std::to_string(log.id) +
           ",\"actor_id\":" + std::to_string(log.actor_id) +
           ",\"actor\":\"" + JsonEscape(log.actor_name) +
           "\",\"action\":\"" + JsonEscape(log.action) +
           "\",\"target_type\":\"" + JsonEscape(log.target_type) +
           "\",\"target_id\":" + std::to_string(log.target_id) +
           ",\"detail\":\"" + JsonEscape(log.detail) +
           "\",\"created_at\":" + std::to_string(log.created_at) + "}";
}

std::string StatsJson(const Dao::AdminStats& stats,
                      const std::vector<Dao::DailyStat>& daily) {
    std::string body = "{\"users\":{\"total\":" + std::to_string(stats.users_total) +
                       ",\"active\":" + std::to_string(stats.users_active) +
                       ",\"banned\":" + std::to_string(stats.users_banned) +
                       ",\"deleted\":" + std::to_string(stats.users_deleted) + "}";
    body += ",\"videos\":{\"total\":" + std::to_string(stats.videos_total) +
            ",\"published\":" + std::to_string(stats.videos_published) +
            ",\"taken_down\":" + std::to_string(stats.videos_taken_down) + "}";
    body += ",\"plays\":" + std::to_string(stats.plays) +
            ",\"play_events\":" + std::to_string(stats.play_events) +
            ",\"events_total\":" + std::to_string(stats.events_total);
    body += ",\"interactions\":" + std::to_string(stats.interactions) +
            ",\"interaction_rate\":" + std::to_string(stats.interaction_rate);
    body += ",\"likes\":" + std::to_string(stats.likes) +
            ",\"comments\":" + std::to_string(stats.comments) +
            ",\"favorites\":" + std::to_string(stats.favorites);
    body += ",\"dau\":" + std::to_string(stats.dau) +
            ",\"new_users_today\":" + std::to_string(stats.new_users_today) +
            ",\"retention_d1\":" + std::to_string(stats.retention_d1);
    body += ",\"daily\":[";
    for (std::size_t i = 0; i < daily.size(); ++i) {
        if (i != 0) {
            body += ',';
        }
        body += "{\"date\":\"" + JsonEscape(daily[i].date) +
                "\",\"dau\":" + std::to_string(daily[i].dau) +
                ",\"plays\":" + std::to_string(daily[i].plays) +
                ",\"interactions\":" + std::to_string(daily[i].interactions) + "}";
    }
    body += "]}";
    return body;
}

/// @brief 管理员鉴权：未登录 401，非管理员 403（含演示态提示）。
/// @return 通过返回 true 并写 view；失败返回 false 并写 error 响应。
bool AdminCheck(AuthService& auth, Dao& dao, const http::Request& request,
                std::optional<TokenView>* view, http::Response* error) {
    const auto token = auth.Authenticate(Header(request, "authorization"));
    if (!token) {
        *error = Unauthorized();
        return false;
    }
    if (!dao.IsAdmin(token->user_id)) {
        *error = ErrorJson(http::Status::Forbidden, "forbidden",
                           "需要管理员权限（DOUYIN_ADMIN_USERS 白名单）");
        return false;
    }
    if (view != nullptr) {
        *view = token;
    }
    return true;
}

#if defined(DOUYIN_HAVE_BENTO_HTTP)
/// HLS 上游 MediaMTX 的实时端点：与 /tmp/mediamtx.yml 的 hlsAddress 一致。
constexpr const char* kHlsUpstreamHost = "127.0.0.1";
constexpr std::uint16_t kHlsUpstreamPort = 8888;
/// 同机回环的 playlist/分片读取应在毫秒级；5s 只兜底 MediaMTX 卡死。
constexpr std::chrono::seconds kHlsUpstreamTimeout{5};

/// @brief GET/HEAD `/hls/**` -> MediaMTX 8888 同路径反代（本地实时 HLS）。
///
/// ## 定位
/// 30080 原有的 `/media/live/live/demo/index.m3u8` 读的是 hlsDirectory 里
/// 的静态副本；MediaMTX 只在启动/切流时写一次 playlist，H8 实测
/// Last-Modified 落后 1 小时。唯一持续刷新的是 8888 的 HTTP 端点，因此
/// 本地与公网观众都必须经这里读实时 playlist。
///
/// ## 步骤
/// step1. 从 `request.target` 切掉 `/hls` 前缀，保留 query（hls.js 的
///        `_HLS_msn`/cache-bust 参数在 query 里）；
/// step2. 同步客户端请求 127.0.0.1:8888，5s 超时（同机回环，正常 <10ms）；
/// step3. 透传状态码与 Content-Type/Cache-Control/ETag/Last-Modified 等头，
///        丢弃 hop-by-hop 与长度/编码头（由 bento 序列化器重算）；
/// step4. 上游不可达返回 503 JSON——不能返回 404，否则 hls.js 会当「流结束」。
///
/// ## 并发/失败语义
/// - 在 bento 的连接 Fiber 里调用；socket 走 hook，等待上游时让出 Fiber，
///   不阻塞 worker 线程（见 src/network/socket.cpp 的 hook 接线）。
/// - 每次请求新建连接，不复用：HLS 轮询间隔 >=1s，keep-alive 收益可忽略。
/// - body 一次性读入后回写：bento 的 `RequestHandler` 只接受完整 Response，
///   没有 chunked 写出接口（include/go2cpp/bento/net/http_server.hpp:178）。
http::Response ProxyHls(const http::Request& request) {
    // step1: 防御性前缀检查；路由层已保证段数匹配。
    const std::string& target = request.target;
    if (target.rfind("/hls/", 0) != 0) {
        return ErrorJson(http::Status::NotFound, "hls_path_invalid");
    }
    std::string upstream_target = target.substr(4);  // 去掉 "/hls"

    // step2: 组装上游请求；条件请求头原样透传（分片 Range / 缓存校验）。
    go2cpp::http::Request upstream;
    upstream.method = request.method == http::Method::Head
                          ? go2cpp::http::Method::Head
                          : go2cpp::http::Method::Get;
    upstream.target = upstream_target;
    upstream.version = "HTTP/1.1";
    upstream.header.set("Host", std::string(kHlsUpstreamHost) + ":" +
                                    std::to_string(kHlsUpstreamPort));
    upstream.header.set("Connection", "close");
    for (const char* name : {"range", "if-none-match", "if-modified-since"}) {
        const auto found = request.headers.find(name);
        if (found != request.headers.end() && !found->second.empty()) {
            upstream.header.set(name, found->second);
        }
    }
    go2cpp::http::Client client(kHlsUpstreamTimeout);
    const go2cpp::http::Result result =
        client.do_request(upstream, kHlsUpstreamHost, kHlsUpstreamPort);
    if (!result.ok() || !result.response) {
        return ErrorJson(http::Status::ServiceUnavailable,
                         "hls_upstream_unreachable", result.message);
    }

    // step3: 透传状态与头；长度/分块/连接管理交给 bento 重新生成。
    http::Response response;
    response.status =
        static_cast<http::Status>(static_cast<int>(result.response->status));
    bool has_content_type = false;
    for (const auto& entry : result.response->header.entries()) {
        const std::string name = LowerAscii(entry.first);
        if (name == "content-length" || name == "transfer-encoding" ||
            name == "connection" || name == "keep-alive" || name == "trailer" ||
            name == "upgrade") {
            continue;
        }
        if (name == "content-type") {
            response.content_type = entry.second;
            has_content_type = true;
        } else if (name == "location") {
            // 上游若重定向到 8888 的绝对地址，改写成同源 /hls 前缀。
            std::string location = entry.second;
            const std::string prefix =
                std::string("http://") + kHlsUpstreamHost + ":" +
                std::to_string(kHlsUpstreamPort);
            if (location.rfind(prefix, 0) == 0) {
                location = "/hls" + location.substr(prefix.size());
            }
            response.headers["location"] = std::move(location);
        } else {
            response.headers[name] = entry.second;
        }
    }
    if (!has_content_type) {
        response.content_type = target.find(".m3u8") != std::string::npos
                                    ? "application/vnd.apple.mpegurl"
                                    : "video/mp2t";
    }
    response.body = result.response->body;
    return response;
}
#else
/// @brief 未启用 bento 的骨架构建：HLS 反代不可用（保留路由形状供前端探测）。
http::Response ProxyHls(const http::Request&) {
    return ErrorJson(http::Status::ServiceUnavailable, "hls_proxy_disabled");
}
#endif

}  // namespace

bool Api::IsPlayableVideo(const Video& video) const {
    if (video.video_path.empty() ||
        video.video_path.find("..") != std::string::npos) {
        return false;
    }
    std::error_code ec;
    const fs::path path = fs::path(m_data_dir) / video.video_path;
    if (!fs::is_regular_file(path, ec)) {
        return false;
    }
    const auto size = fs::file_size(path, ec);
    return !ec && size > 0;
}

void Api::DropUnplayableVideos(std::vector<Video>* videos) const {
    if (videos == nullptr) {
        return;
    }
    std::vector<Video> playable;
    playable.reserve(videos->size());
    for (Video& video : *videos) {
        if (IsPlayableVideo(video)) {
            playable.push_back(std::move(video));
        }
    }
    *videos = std::move(playable);
}

/// @brief 封禁闸门豁免：登录/注册是「换取新身份」，健康检查必须始终可达；
///        静态文件由 HandleRequest 在 Router 之后处理，本来就不经过本闸门。
bool BanGateExempt(std::string_view path) {
    return path == "/api/auth/login" || path == "/api/auth/register" ||
           path == "/healthz";
}

/// @brief 从 Authorization 头解析 token payload 的 uid（**不验签**）。
/// @details 仅用于识别「已被封禁/注销的账号所持旧 token」：ban 时
///          RevokeUserTokens 使 token 先于 status 检查失效，若不再解析 uid，
///          旧 token 只能得到 401，无法给出明确的 403 封禁文案。
///          该结果**绝不用于授权**（授权仍由 handler 的 Authenticate 决定）。
std::int64_t TokenPayloadUserId(std::string_view authorization) {
    constexpr std::string_view kPrefix = "Bearer ";
    if (authorization.size() <= kPrefix.size() ||
        authorization.substr(0, kPrefix.size()) != kPrefix) {
        return 0;
    }
    std::string_view token = authorization.substr(kPrefix.size());
    const auto dot = token.rfind('.');
    if (dot == std::string_view::npos || dot == 0) {
        return 0;
    }
    const std::string payload = Base64UrlDecode(token.substr(0, dot));
    const auto bar = payload.find('|');
    if (bar == std::string::npos || bar == 0) {
        return 0;
    }
    const std::string uid_text = payload.substr(0, bar);
    char* end = nullptr;
    const long long uid = std::strtoll(uid_text.c_str(), &end, 10);
    if (end == uid_text.c_str() || *end != '\0' || uid <= 0) {
        return 0;
    }
    return static_cast<std::int64_t>(uid);
}

void Api::Register(Router& router) {
    // P1（H52）：封禁账号统一闸门。banned/deleted 用户即使持有旧 token，
    // 任何接口（含只读 feed/详情等带 token 请求）都返回 403；匿名请求不受影响
    // （仍按游客口径可读），与「/api/feed 匿名可读」的既有语义区分开。
    // 集中在此包装，避免 118 条路由各自漏检。
    auto route_add = [this, &router](http::Method method, std::string pattern,
                                     Handler handler) {
        router.Add(method, std::move(pattern),
                   [this, handler = std::move(handler)](
                       const http::Request& request,
                       const PathParams& params) -> http::Response {
                       const std::string authorization =
                           Header(request, "authorization");
                       if (!authorization.empty() &&
                           !BanGateExempt(request.path_view())) {
                           const auto view = m_auth.Authenticate(authorization);
                           // 验签成功用 uid；失败则解析 payload 的 uid（banned 旧
                           // token 已被 RevokeUserTokens 吊销，需要仍返回 403）。
                           const std::int64_t uid =
                               view ? view->user_id
                                    : TokenPayloadUserId(authorization);
                           if (uid > 0) {
                               const auto user = dao().GetUser(uid);
                               if (!user || user->status != "active") {
                                   const bool deleted =
                                       user && user->status == "deleted";
                                   return ErrorJson(
                                       http::Status::Forbidden,
                                       deleted ? "account_deleted"
                                               : "account_banned",
                                       deleted ? "账号已注销，无法继续操作"
                                               : "账号已被封禁，如有疑问请联系管理员");
                               }
                           }
                       }
                       return handler(request, params);
                   });
    };

    // 本轮（C）：幂等补齐账号安全/隐私/运营所需列与表（启动时执行一次）。
    {
        std::string schema_error;
        if (!dao().EnsureAccountSchema(&schema_error)) {
            std::fprintf(stderr, "[douyin] 账号/隐私/运营 schema 补齐失败: %s\n",
                         schema_error.c_str());
        }
    }
    {
        // H47：notifications.type 扩展 mention（schema.sql 只读，运行时幂等重建）。
        std::string mention_schema_error;
        if (!dao().EnsureMentionSchema(&mention_schema_error)) {
            std::fprintf(stderr, "[douyin] 提及通知 schema 补齐失败: %s\n",
                         mention_schema_error.c_str());
        }
    }
    {
        // H49：弹幕 @ 通知的 danmaku_id 列（schema.sql 只读，幂等 ALTER 补列）。
        std::string danmaku_mention_schema_error;
        if (!dao().EnsureDanmakuMentionSchema(&danmaku_mention_schema_error)) {
            std::fprintf(stderr, "[douyin] 弹幕提及 schema 补齐失败: %s\n",
                         danmaku_mention_schema_error.c_str());
        }
    }
    {
        std::string live_schema_error;
        if (!dao().EnsureLiveSchema(&live_schema_error)) {
            std::fprintf(stderr, "[douyin] 直播 schema 补齐失败: %s\n",
                         live_schema_error.c_str());
        }
    }
    {
        // L6：弹幕隐藏表（EnsureLiveSchema 在 store/dao.cpp，本轮文件所有权不含该文件，
        // 故以独立幂等补齐方法接线；表本体同时写入 store/schema.sql）。
        std::string live_hide_schema_error;
        if (!dao().EnsureLiveHideSchema(&live_hide_schema_error)) {
            std::fprintf(stderr, "[douyin] 直播弹幕隐藏 schema 补齐失败: %s\n",
                         live_hide_schema_error.c_str());
        }
    }

    // ---------------- 基础/只读 ----------------

    route_add(http::Method::Get, "/healthz", [](const http::Request&, const PathParams&) {
        return Json(http::Status::Ok, "{\"status\":\"ok\"}");
    });

    route_add(http::Method::Get, "/readyz", [this](const http::Request&, const PathParams&) {
        const Counts counts = dao().Stats();
        const bool ready = counts.users > 0 && counts.videos > 0;
        return Json(ready ? http::Status::Ok : http::Status::ServiceUnavailable,
                    std::string("{\"ready\":") + (ready ? "true" : "false") +
                        ",\"users\":" + std::to_string(counts.users) +
                        ",\"videos\":" + std::to_string(counts.videos) + "}");
    });

    route_add(http::Method::Get, "/api/stats", [this](const http::Request&, const PathParams&) {
        const Counts c = dao().Stats();
        return Json(http::Status::Ok,
                    "{\"users\":" + std::to_string(c.users) +
                        ",\"videos\":" + std::to_string(c.videos) +
                        ",\"tags\":" + std::to_string(c.tags) +
                        ",\"video_tags\":" + std::to_string(c.video_tags) +
                        ",\"likes\":" + std::to_string(c.likes) +
                        ",\"comments\":" + std::to_string(c.comments) +
                        ",\"follows\":" + std::to_string(c.follows) +
                        ",\"favorites\":" + std::to_string(c.favorites) +
                        ",\"notifications\":" + std::to_string(c.notifications) + "}");
    });

    route_add(http::Method::Get, "/api/users", [this](const http::Request& request, const PathParams&) {
        const int limit = static_cast<int>(QueryInt(request, "limit", 30));
        const int offset = static_cast<int>(QueryInt(request, "offset", 0));
        return Json(http::Status::Ok, ListJson(dao().ListUsers(limit, offset)));
    });

    route_add(http::Method::Get, "/api/users/:id", [this](const http::Request& request, const PathParams& params) {
        const auto user = dao().GetUser(ParamInt(params, "id"));
        if (!user) {
            return ErrorJson(http::Status::NotFound, "user_not_found");
        }
        // BUG-2：登录态回显「是否已关注」，前端刷新后不再退回「关注」。
        bool is_following = false;
        if (const auto auth = m_auth.Authenticate(Header(request, "authorization"))) {
            if (auth->user_id != user->id) {
                is_following = dao().IsFollowing(auth->user_id, user->id);
            }
        }
        std::string body = ToJson(*user);
        if (!body.empty() && body.back() == '}') {
            body.pop_back();
        }
        body += ",\"is_following\":" + std::string(is_following ? "true" : "false") + "}";
        return Json(http::Status::Ok, body);
    });

    route_add(http::Method::Get, "/api/tags", [this](const http::Request& request, const PathParams&) {
        return Json(http::Status::Ok,
                    ListJson(dao().ListTags(static_cast<int>(QueryInt(request, "limit", 50)))));
    });

    route_add(http::Method::Get, "/api/videos", [this](const http::Request& request, const PathParams&) {
        const int limit = static_cast<int>(QueryInt(request, "limit", 20));
        const auto before = QueryInt(request, "before_id", 0);
        std::vector<Video> videos = dao().ListVideos(limit, before);
        DropUnplayableVideos(&videos);
        return Json(http::Status::Ok, VideoListJson(videos));
    });

    route_add(http::Method::Get, "/api/feed", [this](const http::Request& request,
                                                      const PathParams&) {
        const std::string tab = LowerAscii(Trim(request.query_value("tab")));
        const int limit = std::max(
            1, static_cast<int>(std::min<std::int64_t>(QueryInt(request, "limit", 20), 100)));
        const std::int64_t cursor = QueryInt(request, "cursor", QueryInt(request, "offset", 0));
        const std::int64_t before_id = QueryInt(request, "before_id", 0);
        const std::set<std::int64_t> exclude = ParseIdSet(request.query_value("exclude"));
        const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));

        // A/B（3.3）：与 /api/ab/variant 同源；登录按 u<id>，匿名按客户端 key。
        const auto auth = m_auth.Authenticate(Header(request, "authorization"));
        const std::int64_t viewer_id = auth ? auth->user_id : 0;
        const std::string ab_key =
            auth ? "u" + std::to_string(auth->user_id) : "anon-" + ClientKey(request);
        const AbVariant ab = AssignAbVariant(ab_key);
        // 列表关注态按查看者计算：前端 feedCard 直接读 author_following。
        FollowingLookup following_lookup;
        if (viewer_id != 0) {
            const std::int64_t viewer = viewer_id;
            following_lookup = [this, viewer](std::int64_t author_id) {
                return dao().IsFollowing(viewer, author_id);
            };
        }

        if (tab == "following") {
            if (!auth) {
                return Unauthorized();
            }
            const std::vector<std::int64_t> followees = dao().ListFollowingIds(auth->user_id);
            const std::set<std::int64_t> authors(followees.begin(), followees.end());
            std::vector<Video> following;
            for (Video& video : dao().ListFeed(5000, 0, auth->user_id)) {
                if (authors.find(video.author_id) != authors.end()) {
                    following.push_back(std::move(video));
                }
            }
            // 关注 Tab 是用户主动进入的「关注作者时间线」，不做 24h 已看去重；
            // 去重只约束推荐 Tab（需求 3.3 的「除非关注作者新作」）。
            DropUnplayableVideos(&following);
            return Json(http::Status::Ok,
                        FeedPageJson(following, limit, cursor, {}, "following", false,
                                     ab.variant, following_lookup));
        }

        try {
            std::vector<Video> candidates =
                dao().ListFeed(5000, 0, viewer_id);
            DropUnplayableVideos(&candidates);
            if (candidates.empty() && dao().Stats().videos > 0 &&
                !dao().LastError().empty()) {
                // 读不到已发布视频但库里仍有数据：按需求 3.5 回退时间序并标记降级。
                std::vector<Video> fallback =
                    dao().ListFeed(limit, before_id, viewer_id);
                DropUnplayableVideos(&fallback);
                return Json(http::Status::Ok,
                            FallbackFeedJson(fallback, "recommend", ab.variant,
                                             following_lookup));
            }
            // A/B（3.3）：control=时间序（ListFeed 已 created_at DESC），
            // treatment=热度推荐（RankRecommendVideos）。
            std::vector<Video> ordered;
            if (ab.variant == "treatment") {
                ordered = RankRecommendVideos(candidates, now);
            } else {
                ordered = std::move(candidates);
            }
            return Json(http::Status::Ok,
                        FeedPageJson(ordered, limit, cursor, exclude, "recommend", false,
                                     ab.variant, following_lookup));
        } catch (const std::exception&) {
            std::vector<Video> fallback =
                dao().ListFeed(limit, before_id, viewer_id);
            DropUnplayableVideos(&fallback);
            return Json(http::Status::Ok,
                        FallbackFeedJson(fallback, "recommend", ab.variant,
                                         following_lookup));
        }
    });

    route_add(http::Method::Get, "/api/search", [this](const http::Request& request,
                                                        const PathParams&) {
        std::int64_t viewer_id = 0;
        if (const auto auth =
                m_auth.Authenticate(Header(request, "authorization"))) {
            viewer_id = auth->user_id;
        }
        const std::string raw_q = Trim(request.query_value("q"));
        std::string type = LowerAscii(Trim(request.query_value("type")));
        if (type.empty()) {
            type = "video";
        }
        std::string sort = LowerAscii(Trim(request.query_value("sort")));
        if (sort != "time" && sort != "duration") {
            sort = "hot";
        }
        const int limit = std::max(
            1, static_cast<int>(std::min<std::int64_t>(QueryInt(request, "limit", 20), 50)));
        const int offset = static_cast<int>(QueryInt(request, "offset", 0));
        const bool browse = QueryInt(request, "browse", 0) != 0;
        const std::string query = StripHash(raw_q);
        if (query.empty() && !(browse && type == "video")) {
            return ErrorJson(http::Status::BadRequest, "missing_q", "请输入搜索关键词");
        }
        if (type != "video" && type != "user" && type != "tag") {
            return ErrorJson(http::Status::BadRequest, "invalid_type",
                             "type 支持 video / user / tag");
        }

        if (type == "user") {
            std::vector<User> hits;
            for (User& user : dao().ListUsers(5000, 0)) {
                if (viewer_id > 0 && dao().IsBlocked(viewer_id, user.id)) {
                    continue;
                }
                if (ContainsFold(user.nickname, query) ||
                    ContainsFold(user.username, query)) {
                    hits.push_back(std::move(user));
                }
            }
            // P3-9：一次返回全部命中（上限 50），total 与 items 条数一致。
            const SearchRange range = SearchPageRange(
                static_cast<std::size_t>(offset), limit, hits.size(), browse);
            const std::size_t start = range.start;
            const std::size_t stop = range.stop;
            std::string body = "{\"type\":\"user\",\"q\":\"" + JsonEscape(raw_q) +
                               "\",\"count\":" + std::to_string(stop - start) +
                               ",\"total\":" + std::to_string(hits.size()) + ",\"items\":[";
            for (std::size_t i = start; i < stop; ++i) {
                if (i != start) {
                    body += ',';
                }
                body += ToJson(hits[i]);
            }
            body += "],\"suggestions\":[]}";
            return Json(http::Status::Ok, body);
        }

        if (type == "tag") {
            const std::vector<TagAggregate> aggregates = AggregateTagStats(
                dao().ListFeed(5000, 0, viewer_id), dao().ListTags(5000));
            std::vector<TagAggregate> hits;
            for (const TagAggregate& agg : aggregates) {
                if (ContainsFold(agg.name, query)) {
                    hits.push_back(agg);
                }
            }
            // P3-9：标签搜索同样一次返回全部命中（上限 50）。
            const SearchRange range = SearchPageRange(
                static_cast<std::size_t>(offset), limit, hits.size(), browse);
            const std::size_t start = range.start;
            const std::size_t stop = range.stop;
            std::string body = "{\"type\":\"tag\",\"q\":\"" + JsonEscape(raw_q) +
                               "\",\"count\":" + std::to_string(stop - start) +
                               ",\"total\":" + std::to_string(hits.size()) + ",\"items\":[";
            for (std::size_t i = start; i < stop; ++i) {
                if (i != start) {
                    body += ',';
                }
                body += "{\"id\":" + std::to_string(hits[i].id) +
                        ",\"name\":\"" + JsonEscape(hits[i].name) + "\"" +
                        ",\"video_count\":" + std::to_string(hits[i].videos) +
                        ",\"play_count\":" + std::to_string(hits[i].plays) + "}";
            }
            body += "],\"suggestions\":[]}";
            return Json(http::Status::Ok, body);
        }

        std::vector<Video> published = dao().ListFeed(5000, 0, viewer_id);
        DropUnplayableVideos(&published);
        std::vector<Video> hits;
        for (const Video& video : published) {
            // 标题 / 作者 / 标签是强关联；简介先剥离 #话题 再匹配，
            // 否则 seed 里随机的「#美食 #日常」会让无关视频命中（BUG-7）。
            bool matched = ContainsFold(video.title, query) ||
                           ContainsFold(video.author_nickname, query);
            if (!matched) {
                for (const std::string& tag : video.tags) {
                    if (ContainsFold(tag, query)) {
                        matched = true;
                        break;
                    }
                }
            }
            if (!matched) {
                matched = ContainsFold(StripHashtags(video.description), query);
            }
            if (matched) {
                hits.push_back(video);
            }
        }
        if (sort == "time") {
            std::stable_sort(hits.begin(), hits.end(),
                             [](const Video& left, const Video& right) {
                                 if (left.created_at != right.created_at) {
                                     return left.created_at > right.created_at;
                                 }
                                 return left.id > right.id;
                             });
        } else if (sort == "duration") {
            std::stable_sort(hits.begin(), hits.end(),
                             [](const Video& left, const Video& right) {
                                 if (left.duration_ms != right.duration_ms) {
                                     return left.duration_ms < right.duration_ms;
                                 }
                                 return left.id > right.id;
                             });
        } else {
            std::stable_sort(hits.begin(), hits.end(),
                             [](const Video& left, const Video& right) {
                                 if (VideoHeat(left) != VideoHeat(right)) {
                                     return VideoHeat(left) > VideoHeat(right);
                                 }
                                 return left.id > right.id;
                             });
        }
        // P3-9：关键词搜索一次给全（上限 50 条），total == items.size()；
        // browse 模式保持 limit，供「随便看看」只取 6 条。
        const SearchRange range = SearchPageRange(
            static_cast<std::size_t>(offset), limit, hits.size(), browse);
        const std::size_t start = range.start;
        const std::size_t stop = range.stop;
        std::vector<Video> page(hits.begin() + static_cast<std::ptrdiff_t>(start),
                                hits.begin() + static_cast<std::ptrdiff_t>(stop));
        std::vector<SearchSuggestionItem> suggestions;
        if (page.empty()) {
            suggestions = BuildSuggestions(
                published, FilterBlockedUsers(dao(), viewer_id,
                                              dao().ListUsers(5000, 0)),
                dao().ListTags(5000), query, 6);
            if (suggestions.empty()) {
                // 需求 5.5：无结果也要给替代引导，用热搜标签兜底。
                for (const TagAggregate& tag :
                     AggregateTagStats(published, dao().ListTags(5000))) {
                    if (suggestions.size() >= 6) {
                        break;
                    }
                    suggestions.push_back(SearchSuggestionItem{"tag", tag.name, tag.id});
                }
            }
        }
        const std::string body = "{\"type\":\"video\",\"q\":\"" + JsonEscape(raw_q) +
                                 "\",\"count\":" + std::to_string(page.size()) +
                                 ",\"total\":" + std::to_string(hits.size()) +
                                 ",\"items\":" + VideoItemsJson(page) +
                                 ",\"suggestions\":" + SuggestionsJson(suggestions) + "}";
        return Json(http::Status::Ok, body);
    });

    route_add(http::Method::Get, "/api/search/hot", [this](const http::Request& request,
                                                            const PathParams&) {
        std::int64_t viewer_id = 0;
        if (const auto auth =
                m_auth.Authenticate(Header(request, "authorization"))) {
            viewer_id = auth->user_id;
        }
        const std::string date = Trim(request.query_value("date"));
        const int limit = std::max(
            1, static_cast<int>(std::min<std::int64_t>(QueryInt(request, "limit", 10), 50)));
        std::int64_t start = 0;
        if (!date.empty() && !ParseDateStart(date, &start)) {
            return ErrorJson(http::Status::BadRequest, "invalid_date", "date 需为 YYYY-MM-DD");
        }
        std::vector<Video> videos;
        for (Video& video : dao().ListFeed(5000, 0, viewer_id)) {
            if (start > 0 &&
                (video.created_at < start || video.created_at >= start + 86400)) {
                continue;
            }
            videos.push_back(std::move(video));
        }
        const std::vector<TagAggregate> aggregates =
            AggregateTagStats(videos, dao().ListTags(5000));
        const std::size_t take = std::min<std::size_t>(
            static_cast<std::size_t>(limit), aggregates.size());
        std::string body = "{\"date\":\"" + JsonEscape(date.empty() ? "all" : date) +
                           "\",\"count\":" + std::to_string(take) + ",\"items\":[";
        for (std::size_t i = 0; i < take; ++i) {
            if (i != 0) {
                body += ',';
            }
            body += "{\"rank\":" + std::to_string(i + 1) +
                    ",\"id\":" + std::to_string(aggregates[i].id) +
                    ",\"name\":\"" + JsonEscape(aggregates[i].name) + "\"" +
                    ",\"video_count\":" + std::to_string(aggregates[i].videos) +
                    ",\"play_count\":" + std::to_string(aggregates[i].plays) + "}";
        }
        body += "]}";
        return Json(http::Status::Ok, body);
    });

    route_add(http::Method::Get, "/api/search/suggest",
               [this](const http::Request& request, const PathParams&) {
                   std::int64_t viewer_id = 0;
                   if (const auto auth = m_auth.Authenticate(
                           Header(request, "authorization"))) {
                       viewer_id = auth->user_id;
                   }
                   const std::string raw_q = Trim(request.query_value("q"));
                   const int limit = std::max(
                       1, static_cast<int>(std::min<std::int64_t>(
                              QueryInt(request, "limit", 10), 10)));
                   const std::string query = StripHash(raw_q);
                   if (query.size() < 2) {
                       return Json(http::Status::Ok,
                                   "{\"q\":\"" + JsonEscape(raw_q) +
                                       "\",\"count\":0,\"items\":[]}");
                   }
                   const std::vector<SearchSuggestionItem> items = BuildSuggestions(
                       dao().ListFeed(5000, 0, viewer_id),
                       FilterBlockedUsers(dao(), viewer_id,
                                          dao().ListUsers(5000, 0)),
                       dao().ListTags(5000), query, static_cast<std::size_t>(limit));
                   return Json(http::Status::Ok,
                               "{\"q\":\"" + JsonEscape(raw_q) + "\",\"count\":" +
                                   std::to_string(items.size()) + ",\"items\":" +
                                   SuggestionsJson(items) + "}");
               });

    route_add(http::Method::Get, "/api/videos/:id", [this](const http::Request& request, const PathParams& params) {
        const auto auth = m_auth.Authenticate(Header(request, "authorization"));
        // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
        const auto video = GetVideoForRequest(dao(), ParamInt(params, "id"),
                                              auth ? &*auth : nullptr);
        if (!video || video->status == "deleted") {
            return ErrorJson(http::Status::NotFound, "video_not_found");
        }
        // H39：草稿/审核中仅作者可见；私密/粉丝档走统一可见性裁决。
        // 不可见一律 404，避免通过详情接口探测他人草稿或私密内容。
        if (!VideoVisibleToViewer(dao(), *video, auth ? &*auth : nullptr)) {
            return ErrorJson(http::Status::NotFound, "video_not_found");
        }
        bool favorited = false;
        bool liked = false;
        if (auth) {
            if (dao().IsBlocked(auth->user_id, video->author_id)) {
                return ErrorJson(http::Status::NotFound, "video_not_found");
            }
            favorited = dao().IsFavorited(auth->user_id, video->id);
            liked = dao().IsLiked(auth->user_id, video->id);
        }
        // F14/P3-4：详情页需要转码状态；video_uploads 没有记录时按发布状态兜底，
        // 只新增字段，不改变既有 status/favorited/liked 语义。
        const bool author_following =
            auth && auth->user_id != video->author_id &&
            dao().IsFollowing(auth->user_id, video->author_id);
        std::string detail = VideoJson(*video, favorited, liked, author_following);
        const auto transcode = dao().GetVideoTranscode(video->id);
        const std::string transcode_status =
            transcode.found ? transcode.transcode_status
                            : (video->status == "published" ? "done" : "pending");
        if (!detail.empty() && detail.back() == '}') {
            detail.pop_back();
        }
        detail += ",\"transcode_status\":\"" + JsonEscape(transcode_status) + "\"}";
        return Json(http::Status::Ok, detail);
    });

    route_add(http::Method::Get, "/api/videos/:id/comments",
               [this](const http::Request& request, const PathParams& params) {
                   const int limit = static_cast<int>(QueryInt(request, "limit", 50));
                   const std::int64_t video_id = ParamInt(params, "id");
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                   const auto video = GetVideoForRequest(dao(), video_id,
                                                         auth ? &*auth : nullptr);
                   if (!video || video->status == "deleted" ||
                       !VideoVisibleToViewer(dao(), *video, auth ? &*auth : nullptr)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   bool teen_enabled = false;
                   if (auth) {
                       if (dao().IsBlocked(auth->user_id, video->author_id)) {
                           return ErrorJson(http::Status::NotFound, "video_not_found");
                       }
                       teen_enabled = dao().GetTeenMode(auth->user_id).enabled;
                   }
                   std::vector<Comment> visible;
                   for (const Comment& comment : dao().ListComments(
                            video_id, limit, auth ? auth->user_id : 0)) {
                       if (dao().IsCommentHidden(comment.id)) {
                           continue;
                       }
                       if (auth && dao().IsBlocked(auth->user_id, comment.user_id)) {
                           continue;
                       }
                       if (teen_enabled && !SensitiveWord(comment.content).empty()) {
                           continue;
                       }
                       visible.push_back(comment);
                   }
                   // H47：评论旁快捷关注需要「当前查看者是否已关注评论作者」；
                   // 一次取出关注集合，序列化时逐条注入 following（不改 models.h）。
                   std::set<std::int64_t> following;
                   if (auth) {
                       for (const std::int64_t followee :
                            dao().ListFollowingIds(auth->user_id)) {
                           following.insert(followee);
                       }
                   }
                   std::string body =
                       "{\"count\":" + std::to_string(visible.size()) +
                       ",\"items\":[";
                   for (std::size_t i = 0; i < visible.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       std::string item = ToJson(visible[i]);
                       item.pop_back();  // 去掉结尾 '}'，追加 following 字段
                       item += ",\"following\":" +
                               std::string(following.count(visible[i].user_id) != 0
                                               ? "true"
                                               : "false") +
                               "}";
                       body += item;
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    // ---------------- H45 视频弹幕（增量拉取 + 登录发送） ----------------
    // 与直播弹幕（/api/live/:id/messages）分开：视频弹幕按视频内时间点 time_ms
    // 回放，after_id 只用于增量同步，不参与播放时序。

    route_add(http::Method::Get, "/api/videos/:id/danmaku",
               [this](const http::Request& request, const PathParams& params) {
                   const std::int64_t video_id = ParamInt(params, "id");
                   const std::int64_t after_id = QueryInt(request, "after_id", 0);
                   int limit = static_cast<int>(QueryInt(request, "limit", 100));
                   if (limit < 1) limit = 1;
                   if (limit > 200) limit = 200;
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                   const auto video = GetVideoForRequest(dao(), video_id,
                                                         auth ? &*auth : nullptr);
                   if (!video || video->status == "deleted" ||
                       !VideoVisibleToViewer(dao(), *video,
                                             auth ? &*auth : nullptr)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   const std::vector<Danmaku> items =
                       dao().ListDanmaku(video_id, after_id, limit);
                   std::string body = "{\"count\":" + std::to_string(items.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < items.size(); ++i) {
                       if (i != 0) body += ',';
                       body += DanmakuJson(items[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Post, "/api/videos/:id/danmaku",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   // H56 P1-2：写入口先判视频状态；已删/未发布对作者也一律 404。
                   // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                   const auto video = GetVideoForRequest(dao(), video_id, &*auth);
                   if (!video) {
                       return ErrorJson(http::Status::NotFound, "video_not_found",
                                        "视频不存在或已下架，无法发送弹幕");
                   }
                   if (video->status == "deleted") {
                       return ErrorJson(http::Status::NotFound, "video_not_found",
                                        "视频已删除，无法发送弹幕");
                   }
                   if (video->status != "published") {
                       return ErrorJson(http::Status::NotFound, "video_not_found",
                                        "视频未发布，无法发送弹幕");
                   }
                   if (!VideoVisibleToViewer(dao(), *video, &*auth)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found",
                                        "视频不可见，无法发送弹幕");
                   }
                   const std::string content =
                       Trim(JsonField(request.body, "content"));
                   const int length = Utf8Length(content);
                   if (length < 1 || length > 50) {
                       return ErrorJson(http::Status::BadRequest, "invalid_content",
                                        "弹幕需 1-50 个字符");
                   }
                   const std::string word = SensitiveWord(content);
                   if (!word.empty()) {
                       return ErrorJson(http::Status::UnprocessableEntity,
                                        "sensitive_word", "弹幕包含敏感词：" + word);
                   }
                   const std::int64_t time_ms =
                       JsonInt(request.body, "time_ms", -1);
                   const std::int64_t duration_limit =
                       video->duration_ms > 0 ? video->duration_ms : 3600000;
                   if (time_ms < 0 || time_ms > duration_limit) {
                       return ErrorJson(http::Status::BadRequest, "invalid_time",
                                        "time_ms 需在 0..视频时长 内");
                   }
                   std::string color = Trim(JsonField(request.body, "color"));
                   if (color.empty()) color = "#ffffff";
                   const auto is_hex = [](char ch) {
                       return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') ||
                              (ch >= 'A' && ch <= 'F');
                   };
                   bool valid_color = color.size() == 7 && color[0] == '#';
                   for (std::size_t i = 1; valid_color && i < color.size(); ++i) {
                       valid_color = is_hex(color[i]);
                   }
                   if (!valid_color) {
                       return ErrorJson(http::Status::BadRequest, "invalid_color",
                                        "color 需为 #RRGGBB");
                   }
                   std::string error;
                   const auto item = dao().AddDanmaku(video_id, auth->user_id,
                                                      content, time_ms, color, &error);
                   if (!item) {
                       const http::Status status =
                           error == "video_not_found" ? http::Status::NotFound
                                                      : http::Status::InternalError;
                       return ErrorJson(status,
                                        error.empty() ? "send_failed" : error,
                                        "发送失败");
                   }
                   // H49：弹幕里的 @昵称复用评论的解析通道（users.nickname 最长
                   // 前缀匹配）；找不到昵称忽略，自己 @ 自己不通知。
                   // 每条弹幕独立留痕（danmaku_id 不同），不与评论的 300s 合并。
                   const std::vector<User> mention_users = dao().ListUsers(200, 0);
                   for (const std::int64_t mentioned :
                        ParseMentionUserIds(content, mention_users)) {
                       if (mentioned == auth->user_id) {
                           continue;
                       }
                       dao().AddDanmakuMentionNotification(
                           mentioned, auth->user_id, video_id, item->id,
                           "在弹幕里提到了你：" + Utf8Prefix(content, 30));
                   }
                   return Json(http::Status::Created,
                               "{\"ok\":true,\"item\":" + DanmakuJson(*item) + "}");
               });

    // ---------------- 创作者数据中心（H46） ----------------
    // 必须注册在 /api/users/:id/stats 之前：Router 先命中者生效，否则 "me" 会被
    // 当成用户 id 解析（404）。
    route_add(http::Method::Get, "/api/users/me/stats",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return ErrorJson(http::Status::Unauthorized, "unauthorized",
                                        "请先登录");
                   }
                   const CreatorStats stats = dao().GetCreatorStats(auth->user_id, 7);
                   std::string body =
                       "{\"user_id\":" + std::to_string(auth->user_id) +
                       ",\"summary\":{\"videos\":" + std::to_string(stats.videos) +
                       ",\"total_views\":" + std::to_string(stats.total_views) +
                       ",\"total_likes\":" + std::to_string(stats.total_likes) +
                       ",\"followers\":" + std::to_string(stats.followers) +
                       ",\"following\":" + std::to_string(stats.following) +
                       "},\"trend\":[";
                   for (std::size_t i = 0; i < stats.trend.size(); ++i) {
                       if (i != 0) body += ',';
                       body += "{\"date\":\"" + JsonEscape(stats.trend[i].date) +
                               "\",\"views\":" +
                               std::to_string(stats.trend[i].views) +
                               ",\"likes\":" +
                               std::to_string(stats.trend[i].likes) + "}";
                   }
                   body += "],\"top_videos\":[";
                   for (std::size_t i = 0; i < stats.top_videos.size(); ++i) {
                       if (i != 0) body += ',';
                       const CreatorStats::TopVideo& video = stats.top_videos[i];
                       body += "{\"id\":" + std::to_string(video.id) +
                               ",\"title\":\"" + JsonEscape(video.title) +
                               "\",\"cover\":\"" + JsonEscape(video.cover) +
                               "\",\"view_count\":" +
                               std::to_string(video.view_count) +
                               ",\"like_count\":" +
                               std::to_string(video.like_count) + "}";
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Get, "/api/users/:id/stats", [this](const http::Request&, const PathParams& params) {
        const auto user_id = ParamInt(params, "id");
        if (!dao().GetUser(user_id)) {
            return ErrorJson(http::Status::NotFound, "user_not_found");
        }
        const UserStats stats = dao().GetUserStats(user_id);
        return Json(http::Status::Ok,
                    "{\"user_id\":" + std::to_string(user_id) +
                        ",\"videos\":" + std::to_string(stats.videos) +
                        ",\"likes\":" + std::to_string(stats.likes) +
                        ",\"followers\":" + std::to_string(stats.followers) +
                        ",\"following\":" + std::to_string(stats.following) + "}");
    });

    // ---------------- 鉴权（S9） ----------------

    route_add(http::Method::Post, "/api/auth/register",
               [this](const http::Request& request, const PathParams&) {
                   const auto limit = m_auth.AllowRegister(ClientKey(request));
                   if (!limit.allowed) {
                       return TooMany(limit.retry_after);
                   }
                   const std::string account =
                       LowerAscii(Trim(JsonField(request.body, "account")));
                   const std::string password = JsonField(request.body, "password");
                   const std::string nickname =
                       Trim(JsonField(request.body, "nickname"));
                   if (!ValidAccount(account)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_account",
                                        "手机号需 6-20 位数字，或使用邮箱注册");
                   }
                   if (password.size() < 6 || password.size() > 72) {
                       return ErrorJson(http::Status::BadRequest, "invalid_password",
                                        "密码需 6-72 个字符");
                   }
                   if (!ValidNickname(nickname)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_nickname",
                                        "昵称需 2-20 个字符");
                   }
                   User existing;
                   std::string hash;
                   if (dao().GetAccount(account, &existing, &hash)) {
                       return ErrorJson(http::Status::Conflict, "account_taken",
                                        "该手机号/邮箱已注册");
                   }
                   if (dao().NicknameExists(nickname, 0)) {
                       return ErrorJson(http::Status::Conflict, "nickname_taken",
                                        "昵称已被占用");
                   }
                   std::string error;
                   const std::int64_t user_id = dao().CreateUser(
                       account, nickname, MakePasswordHash(password), &error);
                   if (user_id <= 0) {
                       return ErrorJson(http::Status::Conflict, "register_failed", error);
                   }
                   const auto user = dao().GetUser(user_id);
                   return Json(http::Status::Created,
                               "{\"token\":\"" + m_auth.IssueToken(user_id) +
                                   "\",\"expires_in\":" +
                                   std::to_string(24 * 60 * 60) + ",\"user\":" +
                                   (user ? ToJson(*user) : std::string("null")) + "}");
               });

    route_add(http::Method::Post, "/api/auth/login",
               [this](const http::Request& request, const PathParams&) {
                   const auto limit = m_auth.AllowLogin(ClientKey(request));
                   if (!limit.allowed) {
                       return TooMany(limit.retry_after);
                   }
                   const std::string account =
                       LowerAscii(Trim(JsonField(request.body, "account")));
                   const std::string password = JsonField(request.body, "password");
                   if (account.empty() || password.empty()) {
                       return ErrorJson(http::Status::BadRequest, "missing_credentials",
                                        "账号和密码都不能为空");
                   }
                   User user;
                   std::string hash;
                   if (!dao().GetAccount(account, &user, &hash)) {
                       return ErrorJson(http::Status::Unauthorized,
                                        "invalid_credentials", "账号或密码错误");
                   }
                   // 1.5 注销 / 10.1 封禁：被删除/封禁账号拒绝登录。
                   if (user.status == "deleted") {
                       return ErrorJson(http::Status::Forbidden, "account_deleted",
                                        "账号已注销（30 天冷静期内可联系客服恢复）");
                   }
                   if (user.status == "banned") {
                       return ErrorJson(http::Status::Forbidden, "account_banned",
                                        "账号已被封禁，如有疑问请联系管理员");
                   }
                   int retry_after = 0;
                   if (m_auth.IsLocked(user.id, &retry_after)) {
                       return TooManyLocked(retry_after);
                   }
                   if (!VerifyPassword(password, hash)) {
                       const int locked = m_auth.RecordLoginFailure(user.id);
                       if (locked > 0) {
                           return TooManyLocked(locked);
                       }
                       return ErrorJson(http::Status::Unauthorized,
                                        "invalid_credentials", "账号或密码错误");
                   }
                   m_auth.ResetLoginFailures(user.id);
                   // 1.4 异常登录提示：对比上次登录 IP/时间（简化，无设备指纹）。
                   Dao::LoginMeta meta;
                   const bool has_meta = dao().GetLoginMeta(user.id, &meta);
                   const std::string client_ip = ClientKey(request);
                   const bool new_ip = has_meta && !meta.last_login_ip.empty() &&
                                       meta.last_login_ip != client_ip;
                   const std::int64_t gap_days =
                       (has_meta && meta.last_login_at > 0)
                           ? (NowSeconds() - meta.last_login_at) / 86400
                           : 0;
                   const std::string unusual =
                       std::string("{\"new_ip\":") + (new_ip ? "true" : "false") +
                       ",\"inactive_days\":" + std::to_string(gap_days) +
                       ",\"first_login\":" +
                       ((has_meta && meta.last_login_at > 0) ? "false" : "true") + "}";
                   dao().TouchLogin(user.id, client_ip);
                   dao().AddEvent(user.id, "login", "user:" + std::to_string(user.id), 0);
                   return Json(http::Status::Ok,
                               "{\"token\":\"" + m_auth.IssueToken(user.id) +
                                   "\",\"expires_in\":" +
                                   std::to_string(24 * 60 * 60) + ",\"user\":" +
                                   ToJson(user) + ",\"last_login_at\":" +
                                   std::to_string(meta.last_login_at) +
                                   ",\"last_login_ip\":\"" +
                                   JsonEscape(meta.last_login_ip) +
                                   "\",\"unusual_login\":" + unusual + "}");
               });

    route_add(http::Method::Post, "/api/auth/logout",
               [this](const http::Request& request, const PathParams&) {
                   const std::string header = Header(request, "authorization");
                   const auto view = m_auth.Authenticate(header);
                   if (!view) {
                       return Unauthorized();
                   }
                   constexpr std::string_view prefix = "Bearer ";
                   m_auth.RevokeToken(header.substr(prefix.size()));
                   return Json(http::Status::Ok, "{\"ok\":true}");
               });

    route_add(http::Method::Get, "/api/auth/me",
               [this](const http::Request& request, const PathParams&) {
                   const auto view = m_auth.Authenticate(Header(request, "authorization"));
                   if (!view) {
                       return Unauthorized();
                   }
                   const auto user = dao().GetUser(view->user_id);
                   if (!user) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   if (user->status != "active") {
                       return ErrorJson(http::Status::Forbidden, "account_inactive",
                                        "账号状态为 " + user->status);
                   }
                   return Json(http::Status::Ok, ToJson(*user));
               });

    // ---------------- 上传 / 草稿 / 发布（S4.2 + S6.2） ----------------

    route_add(http::Method::Post, "/api/videos",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto limit = m_auth.AllowUpload(auth->user_id);
                   if (!limit.allowed) {
                       return TooMany(limit.retry_after);
                   }
                   const std::string idempotency = Header(request, "idempotency-key");
                   if (idempotency.empty() || idempotency.size() > 128) {
                       return ErrorJson(http::Status::BadRequest,
                                        "idempotency_key_required",
                                        "上传必须携带 Idempotency-Key（≤128 字符）");
                   }
                   if (auto existing = dao().FindIdempotentVideo(
                           "video_upload", idempotency, auth->user_id)) {
                       if (auto video = dao().GetVideo(*existing)) {
                           std::string task_id;
                           if (m_queue != nullptr) {
                               TranscodeTask task;
                               if (m_queue->FindByVideo(*existing, &task)) {
                                   task_id = task.task_id;
                               }
                           }
                           std::string body = "{\"idempotent\":true";
                           if (!task_id.empty()) {
                               body += ",\"task_id\":\"" + task_id + "\"";
                           }
                           body += ",\"kind\":\"" + JsonEscape(video->kind) + "\"";
                           body += ",\"video\":" + VideoJson(*video, false) + "}";
                           return Json(http::Status::Ok, std::move(body));
                       }
                   }
                   const std::string content_type = Header(request, "content-type");
                   if (content_type.find("multipart/form-data") == std::string::npos) {
                       return ErrorJson(http::Status::BadRequest,
                                        "multipart_required",
                                        "Content-Type 必须是 multipart/form-data");
                   }
                   MultipartOptions options;
                   options.upload_dir = m_data_dir + "/media";
                   options.max_file_bytes = 32ull * 1024 * 1024;
                   MultipartForm form;
                   std::string parse_error;
                   if (!ParseMultipart(request.body, content_type, options, &form,
                                       &parse_error)) {
                       return ErrorJson(http::Status::BadRequest, "upload_parse_failed",
                                        parse_error);
                   }
                   auto file_it = form.files.find("video");
                   if (file_it == form.files.end()) {
                       file_it = form.files.find("file");
                   }
                   if (file_it == form.files.end()) {
                       return ErrorJson(http::Status::BadRequest, "video_file_required",
                                        "缺少视频文件字段 video/file");
                   }
                   const std::string title = Trim(form.fields["title"]);
                   const std::string description = Trim(form.fields["description"]);
                   const std::vector<std::string> tags =
                       ParseTags(form.fields["tags"]);
                   if (!ValidTitle(title)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_title",
                                        "标题需 2-100 个字符");
                   }
                   if (tags.empty() || tags.size() > 5) {
                       return ErrorJson(http::Status::BadRequest, "invalid_tags",
                                        "标签需 1-5 个");
                   }
                   if (description.size() > 1200) {
                       return ErrorJson(http::Status::BadRequest, "invalid_description",
                                        "简介过长（≤1200 字节）");
                   }

                   const std::string input_rel = file_it->second.saved_path;
                   const std::string input_abs = m_data_dir + "/media/" + input_rel;
                   const std::string stem = RandomHex(8);
                   const std::string transcoded_rel = "videos/" + stem + "_t.mp4";
                   const std::string cover_rel = "covers/" + stem + ".jpg";
                   const std::string transcoded_abs =
                       m_data_dir + "/media/" + transcoded_rel;
                   const std::string cover_abs = m_data_dir + "/media/" + cover_rel;

                   // 时长策略（2026-11-30）：上传入口必须服务端探测时长。
                   // ffprobe 只读容器头（几十毫秒），且发生在建行/DB 写之前，
                   // 不占用全局 DB 锁；>60 分钟直接 400，避免脏行入队。
                   MediaPipeline pipeline;
                   MediaProbe probe;
                   std::string probe_error;
                   if (!pipeline.Probe(input_abs, &probe, &probe_error) ||
                       probe.duration_seconds <= 0.0) {
                       // BUG-1：内部命令/ffprobe 细节只写服务端日志，不回显给用户。
                       std::fprintf(stderr, "[douyin] media probe failed: %s\n",
                                    probe_error.c_str());
                       return ErrorJson(http::Status::BadRequest, "media_unavailable",
                                        "视频处理服务暂不可用，请稍后重试；"
                                        "本次未创建作品，可重新上传");
                   }
                   const std::int64_t duration_ms =
                       static_cast<std::int64_t>(probe.duration_seconds * 1000.0);
                   if (duration_ms > MAX_VIDEO_DURATION_MS) {
                       const std::int64_t minutes = (duration_ms + 59999) / 60000;
                       return ErrorJson(http::Status::BadRequest, "video_too_long",
                                        "视频最长 60 分钟，当前 " +
                                            std::to_string(minutes) + " 分钟");
                   }

                   // 队列已满时先拒绝，避免写入「永远不会被转码」的脏行。
                   if (m_queue != nullptr) {
                       const auto queue_stats = m_queue->Stats();
                       if (queue_stats.queued >= queue_stats.max_queued) {
                           http::Response response = ErrorJson(
                               http::Status::ServiceUnavailable,
                               "transcode_queue_full",
                               "转码队列已满（上限 " +
                                   std::to_string(queue_stats.max_queued) +
                                   "），请稍后重试");
                           response.headers["Retry-After"] = "5";
                           return response;
                       }
                   }

                   NewVideo input;
                   input.author_id = auth->user_id;
                   input.title = title;
                   input.description = description;
                   input.video_path = "media/" + input_rel;
                   const auto cover_it = form.files.find("cover");
                   if (cover_it != form.files.end()) {
                       input.cover_path = "media/" + cover_it->second.saved_path;
                   }
                   input.duration_ms = duration_ms;
                   input.kind = VideoKindForDuration(duration_ms);
                   input.width = probe.width > 0 ? probe.width : 640;
                   input.height = probe.height > 0 ? probe.height : 360;
                   input.audio_codec = probe.has_audio ? probe.audio_codec : "aac";
                   input.has_audio = probe.has_audio;
                   input.status = "draft";
                   input.transcode_status = "pending";
                   input.original_path = "media/" + input_rel;
                   input.tags = tags;
                   std::string create_error;
                   const auto created = dao().CreateVideo(input, &create_error);
                   if (!created) {
                       return ErrorJson(http::Status::InternalError, "create_failed",
                                        create_error);
                   }
                   dao().SaveIdempotent("video_upload", idempotency, auth->user_id,
                                        created->id);

                   std::string task_id;
                   if (m_queue != nullptr) {
                       TranscodeJob job;
                       job.video_id = created->id;
                       job.input_path = input_abs;
                       job.output_path = transcoded_abs;
                       job.cover_path = cover_abs;
                       job.idempotency_scope = "video_transcode";
                       job.idempotency_key = idempotency;
                       const auto submitted = m_queue->Submit(std::move(job));
                       if (!submitted.accepted) {
                           dao().UpdateVideoTranscode(created->id, "failed",
                                                      "transcode_queue_full");
                           http::Response response = ErrorJson(
                               http::Status::ServiceUnavailable,
                               "transcode_queue_full", "转码队列已满，请稍后重试");
                           response.headers["Retry-After"] = "5";
                           return response;
                       }
                       task_id = submitted.task_id;
                   }
                   std::string body = "{\"idempotent\":false,\"async\":";
                   body += m_queue != nullptr ? "true" : "false";
                   body += ",\"kind\":\"" + JsonEscape(created->kind) + "\"";
                   body += ",\"video_id\":" + std::to_string(created->id);
                   if (!task_id.empty()) {
                       body += ",\"task_id\":\"" + task_id + "\"";
                       body += ",\"status_url\":\"/api/videos/" +
                               std::to_string(created->id) + "/status\"";
                   }
                   body += ",\"video\":" + VideoJson(*created, false) + "}";
                   return Json(m_queue != nullptr ? http::Status::Accepted
                                                  : http::Status::Created,
                               std::move(body));
               });

    route_add(http::Method::Post, "/api/videos/draft",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string title = Trim(JsonField(request.body, "title"));
                   const std::string description = Trim(JsonField(request.body, "description"));
                   const std::vector<std::string> tags =
                       ParseTags(JsonField(request.body, "tags"));
                   const std::string video_path = Trim(JsonField(request.body, "video_path"));
                   const std::string cover_path = Trim(JsonField(request.body, "cover_path"));
                   if (!ValidTitle(title)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_title",
                                        "标题需 2-100 个字符");
                   }
                   if (tags.size() > 5) {
                       return ErrorJson(http::Status::BadRequest, "invalid_tags", "最多 5 个标签");
                   }
                   if (!SafeRelativePath(video_path) || !SafeRelativePath(cover_path)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_path",
                                        "媒体路径非法");
                   }
                   NewVideo input;
                   input.author_id = auth->user_id;
                   input.title = title;
                   input.description = description;
                   input.video_path = video_path;
                   input.cover_path = cover_path;
                   input.status = "draft";
                   input.transcode_status = "pending";
                   input.tags = tags;
                   std::string error;
                   const auto created = dao().CreateVideo(input, &error);
                   if (!created) {
                       return ErrorJson(http::Status::InternalError, "create_failed", error);
                   }
                   return Json(http::Status::Created,
                               "{\"video\":" + VideoJson(*created, false) + "}");
               });

    route_add(http::Method::Post, "/api/videos/:id/publish",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   std::string error;
                   const auto video = dao().PublishVideo(
                       ParamInt(params, "id"), auth->user_id, &error);
                   if (!video) {
                       if (error == "forbidden") {
                           return ErrorJson(http::Status::Forbidden, "forbidden",
                                            "只能发布自己的视频");
                       }
                       if (error.rfind("invalid_state:", 0) == 0) {
                           return ErrorJson(http::Status::Conflict, "invalid_state",
                                            "当前状态不可发布");
                       }
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"kind\":\"" + JsonEscape(video->kind) +
                                   "\",\"video\":" + VideoJson(*video, false) + "}");
               });

    // ---------------- 转码任务状态 + 分片上传（S6.3 / 500MB） ----------------

    route_add(http::Method::Get, "/api/transcode/queue",
               [this](const http::Request&, const PathParams&) {
                   if (m_queue == nullptr) {
                       return Json(http::Status::Ok,
                                   "{\"enabled\":false,\"workers\":0,\"queued\":0}");
                   }
                   const auto stats = m_queue->Stats();
                   return Json(http::Status::Ok,
                               "{\"enabled\":true,\"workers\":" +
                                   std::to_string(stats.workers) + ",\"running\":" +
                                   std::to_string(stats.running) + ",\"queued\":" +
                                   std::to_string(stats.queued) + ",\"max_queued\":" +
                                   std::to_string(stats.max_queued) + ",\"accepted\":" +
                                   std::to_string(stats.accepted) + ",\"done\":" +
                                   std::to_string(stats.done) + ",\"failed\":" +
                                   std::to_string(stats.failed) + ",\"rejected\":" +
                                   std::to_string(stats.rejected) +
                                   ",\"idempotent_hits\":" +
                                   std::to_string(stats.idempotent_hits) + "}");
               });

    // 转码进度/状态：先查内存任务快照，查不到回落 DB 的 transcode_status。
    route_add(http::Method::Get, "/api/videos/:id/status",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   const auto video = dao().GetVideo(video_id);
                   if (!video) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   if (video->author_id != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "只能查看自己视频的转码状态");
                   }
                   TranscodeTask task;
                   const bool has_task =
                       m_queue != nullptr && m_queue->FindByVideo(video_id, &task);
                   const std::string state =
                       has_task ? TranscodeStateName(task.state)
                                : dao().GetVideoTranscode(video_id).transcode_status;
                   return Json(http::Status::Ok,
                               "{\"video_id\":" + std::to_string(video_id) +
                                   ",\"state\":\"" + state +
                                   "\",\"transcode_status\":\"" + state +
                                   "\",\"progress\":" +
                                   std::to_string(has_task ? task.progress : 0) +
                                   ",\"task_id\":\"" +
                                   (has_task ? task.task_id : std::string()) +
                                   "\",\"video_path\":\"" + video->video_path +
                                   "\",\"cover_path\":\"" + video->cover_path +
                                   "\",\"transcoded\":" +
                                   ((has_task && task.state == TranscodeState::Done)
                                        ? "true"
                                        : "false") +
                                   ",\"error\":\"" +
                                   JsonEscape(has_task ? task.error : std::string()) +
                                   "\"}");
               });

    // 分片上传 1/4：创建会话（客户端切 ≤8 MiB 分片，绕开 bento body 上限）。
    route_add(http::Method::Post, "/api/videos/uploads",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto limit = m_auth.AllowUpload(auth->user_id);
                   if (!limit.allowed) {
                       return TooMany(limit.retry_after);
                   }
                   const std::string title = Trim(JsonField(request.body, "title"));
                   const std::string description =
                       Trim(JsonField(request.body, "description"));
                   const std::string tags_text = JsonField(request.body, "tags");
                   const std::vector<std::string> tags = ParseTags(tags_text);
                   const std::string filename = Trim(JsonField(request.body, "filename"));
                   const std::int64_t size = JsonInt(request.body, "size", 0);
                   const std::int64_t total_parts =
                       JsonInt(request.body, "total_parts", 0);
                   if (!ValidTitle(title)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_title",
                                        "标题需 2-100 个字符");
                   }
                   if (tags.empty() || tags.size() > 5) {
                       return ErrorJson(http::Status::BadRequest, "invalid_tags",
                                        "标签需 1-5 个");
                   }
                   if (size <= 0 || size > kUploadMaxBytes) {
                       return ErrorJson(http::Status::PayloadTooLarge, "file_too_large",
                                        "单文件上限 500 MiB");
                   }
                   const std::int64_t max_parts =
                       (kUploadMaxBytes + static_cast<std::int64_t>(kPartBytes) - 1) /
                       static_cast<std::int64_t>(kPartBytes);
                   if (total_parts <= 0 || total_parts > max_parts) {
                       return ErrorJson(http::Status::BadRequest, "invalid_parts",
                                        "total_parts 非法（1..64）");
                   }
                   const std::string upload_id = "up_" + RandomHex(12);
                   const std::string dir = m_data_dir + "/tmp/uploads/" + upload_id;
                   std::error_code ec;
                   fs::create_directories(dir, ec);
                   if (ec) {
                       return ErrorJson(http::Status::InternalError,
                                        "upload_dir_failed", ec.message());
                   }
                   std::ofstream meta(dir + "/meta.txt", std::ios::trunc);
                   meta << "user_id=" << auth->user_id << "\n"
                        << "title=" << title << "\n"
                        << "description=" << description << "\n"
                        << "tags=" << tags_text << "\n"
                        << "filename=" << filename << "\n"
                        << "size=" << size << "\n"
                        << "total_parts=" << total_parts << "\n"
                        << "created_at=" << NowSeconds() << "\n";
                   if (!meta) {
                       return ErrorJson(http::Status::InternalError,
                                        "upload_meta_failed", "写 meta 失败");
                   }
                   return Json(http::Status::Created,
                               "{\"upload_id\":\"" + upload_id +
                                   "\",\"part_size\":" + std::to_string(kPartBytes) +
                                   ",\"total_parts\":" + std::to_string(total_parts) +
                                   ",\"complete_url\":\"/api/videos/uploads/" +
                                   upload_id + "/complete\"}");
               });

    // 分片上传 2/4：写一个分片（body 是原始二进制，≤8 MiB）。
    route_add(http::Method::Put, "/api/videos/uploads/:id/parts/:index",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string upload_id =
                       params.count("id") != 0 ? params.at("id") : std::string();
                   if (!ValidUploadId(upload_id)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_upload_id");
                   }
                   const std::int64_t index = ParamInt(params, "index");
                   const std::string dir = m_data_dir + "/tmp/uploads/" + upload_id;
                   const auto meta = ReadKeyValueFile(dir + "/meta.txt");
                   if (meta.empty()) {
                       return ErrorJson(http::Status::NotFound, "upload_not_found");
                   }
                   const std::int64_t owner = std::strtoll(meta.at("user_id").c_str(), nullptr, 10);
                   const std::int64_t total_parts =
                       std::strtoll(meta.at("total_parts").c_str(), nullptr, 10);
                   if (owner != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "不能写他人的上传会话");
                   }
                   if (index < 0 || index >= total_parts) {
                       return ErrorJson(http::Status::BadRequest, "invalid_part_index",
                                        "分片序号越界");
                   }
                   if (request.body.empty() ||
                       request.body.size() > kPartBytes) {
                       return ErrorJson(http::Status::PayloadTooLarge,
                                        "invalid_part_size",
                                        "分片大小需在 1..8 MiB");
                   }
                   const std::string part_path =
                       dir + "/part_" + std::to_string(index);
                   std::ofstream out(part_path, std::ios::binary | std::ios::trunc);
                   out.write(request.body.data(),
                             static_cast<std::streamsize>(request.body.size()));
                   if (!out) {
                       return ErrorJson(http::Status::InternalError,
                                        "part_write_failed", "写分片失败");
                   }
                   return Json(http::Status::Ok,
                               "{\"upload_id\":\"" + upload_id + "\",\"index\":" +
                                   std::to_string(index) + ",\"size\":" +
                                   std::to_string(request.body.size()) + "}");
               });

    // 分片上传 3/4：按序拼接（64 KiB 缓冲，不整文件进内存）+ 入队转码。
    route_add(http::Method::Post, "/api/videos/uploads/:id/complete",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string upload_id =
                       params.count("id") != 0 ? params.at("id") : std::string();
                   if (!ValidUploadId(upload_id)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_upload_id");
                   }
                   const std::string dir = m_data_dir + "/tmp/uploads/" + upload_id;
                   const auto meta = ReadKeyValueFile(dir + "/meta.txt");
                   if (meta.empty()) {
                       return ErrorJson(http::Status::NotFound, "upload_not_found");
                   }
                   const std::int64_t owner = std::strtoll(meta.at("user_id").c_str(), nullptr, 10);
                   if (owner != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "不能完成他人的上传会话");
                   }
                   const std::int64_t declared_size =
                       std::strtoll(meta.at("size").c_str(), nullptr, 10);
                   const std::int64_t total_parts =
                       std::strtoll(meta.at("total_parts").c_str(), nullptr, 10);
                   if (m_queue != nullptr) {
                       const auto queue_stats = m_queue->Stats();
                       if (queue_stats.queued >= queue_stats.max_queued) {
                           http::Response response = ErrorJson(
                               http::Status::ServiceUnavailable,
                               "transcode_queue_full", "转码队列已满，请稍后重试");
                           response.headers["Retry-After"] = "5";
                           return response;
                       }
                   }
                   const std::string stem = RandomHex(8);
                   const std::string merged_rel = "videos/" + stem + "_src.mp4";
                   const std::string merged_abs = m_data_dir + "/media/" + merged_rel;
                   std::error_code ec;
                   fs::create_directories(m_data_dir + "/media/videos", ec);
                   std::ofstream merged(merged_abs,
                                        std::ios::binary | std::ios::trunc);
                   if (!merged) {
                       return ErrorJson(http::Status::InternalError,
                                        "merge_open_failed", "无法创建合并文件");
                   }
                   std::vector<char> buffer(64 * 1024);
                   std::int64_t merged_bytes = 0;
                   for (std::int64_t i = 0; i < total_parts; ++i) {
                       std::ifstream part(dir + "/part_" + std::to_string(i),
                                          std::ios::binary);
                       if (!part) {
                           merged.close();
                           fs::remove(merged_abs, ec);
                           return ErrorJson(http::Status::BadRequest,
                                            "missing_part",
                                            "缺少分片 " + std::to_string(i));
                       }
                       while (part.read(buffer.data(),
                                        static_cast<std::streamsize>(buffer.size())) ||
                              part.gcount() > 0) {
                           merged.write(buffer.data(), part.gcount());
                           merged_bytes += part.gcount();
                           if (!merged) {
                               break;
                           }
                       }
                   }
                   merged.close();
                   if (merged_bytes != declared_size) {
                       fs::remove(merged_abs, ec);
                       return ErrorJson(http::Status::BadRequest, "size_mismatch",
                                        "合并大小与声明不一致");
                   }
                   // 魔数校验：读前 64 字节判断 ISO BMFF。
                   std::string head(64, '\0');
                   {
                       std::ifstream input(merged_abs, std::ios::binary);
                       input.read(head.data(), static_cast<std::streamsize>(head.size()));
                       head.resize(static_cast<std::size_t>(input.gcount()));
                   }
                   if (!LooksLikeMp4(head)) {
                       fs::remove(merged_abs, ec);
                       return ErrorJson(http::Status::BadRequest, "invalid_media",
                                        "合并结果不是 MP4/MOV（缺 ftyp）");
                   }
                   // 时长策略（2026-11-30）：合并完成后服务端探测；超限删除
                   // 临时合并文件并 400，避免 >60 分钟视频落盘/入库。
                   MediaPipeline pipeline;
                   MediaProbe probe;
                   std::string probe_error;
                   if (!pipeline.Probe(merged_abs, &probe, &probe_error) ||
                       probe.duration_seconds <= 0.0) {
                       fs::remove(merged_abs, ec);
                       // BUG-1：内部命令细节只进服务端日志，不回显给用户。
                       std::fprintf(stderr, "[douyin] media probe failed: %s\n",
                                    probe_error.c_str());
                       return ErrorJson(http::Status::BadRequest, "media_unavailable",
                                        "视频处理服务暂不可用，请稍后重试；"
                                        "本次未创建作品，可重新上传");
                   }
                   const std::int64_t duration_ms =
                       static_cast<std::int64_t>(probe.duration_seconds * 1000.0);
                   if (duration_ms > MAX_VIDEO_DURATION_MS) {
                       fs::remove(merged_abs, ec);
                       const std::int64_t minutes = (duration_ms + 59999) / 60000;
                       return ErrorJson(http::Status::BadRequest, "video_too_long",
                                        "视频最长 60 分钟，当前 " +
                                            std::to_string(minutes) + " 分钟");
                   }
                   NewVideo input;
                   input.author_id = auth->user_id;
                   input.title = meta.at("title");
                   input.description = meta.at("description");
                   input.video_path = "media/" + merged_rel;
                   input.duration_ms = duration_ms;
                   input.kind = VideoKindForDuration(duration_ms);
                   input.width = probe.width > 0 ? probe.width : 640;
                   input.height = probe.height > 0 ? probe.height : 360;
                   input.audio_codec = probe.has_audio ? probe.audio_codec : "aac";
                   input.has_audio = probe.has_audio;
                   input.status = "draft";
                   input.transcode_status = "pending";
                   input.original_path = "media/" + merged_rel;
                   input.tags = ParseTags(meta.at("tags"));
                   std::string create_error;
                   const auto created = dao().CreateVideo(input, &create_error);
                   if (!created) {
                       fs::remove(merged_abs, ec);
                       return ErrorJson(http::Status::InternalError, "create_failed",
                                        create_error);
                   }
                   const std::string transcoded_rel = "videos/" + stem + "_t.mp4";
                   const std::string cover_rel = "covers/" + stem + ".jpg";
                   std::string task_id;
                   if (m_queue != nullptr) {
                       TranscodeJob job;
                       job.video_id = created->id;
                       job.input_path = merged_abs;
                       job.output_path = m_data_dir + "/media/" + transcoded_rel;
                       job.cover_path = m_data_dir + "/media/" + cover_rel;
                       job.idempotency_scope = "video_transcode";
                       job.idempotency_key = upload_id;
                       const auto submitted = m_queue->Submit(std::move(job));
                       if (!submitted.accepted) {
                           dao().UpdateVideoTranscode(created->id, "failed",
                                                      "transcode_queue_full");
                           http::Response response = ErrorJson(
                               http::Status::ServiceUnavailable,
                               "transcode_queue_full", "转码队列已满，请稍后重试");
                           response.headers["Retry-After"] = "5";
                           return response;
                       }
                       task_id = submitted.task_id;
                   }
                   fs::remove_all(dir, ec);
                   return Json(http::Status::Accepted,
                               "{\"idempotent\":false,\"async\":true,\"upload_id\":\"" +
                                   upload_id + "\",\"video_id\":" +
                                   std::to_string(created->id) + ",\"task_id\":\"" +
                                   task_id + "\",\"status_url\":\"/api/videos/" +
                                   std::to_string(created->id) + "/status\",\"video\":" +
                                   VideoJson(*created, false) + "}");
               });

    // 分片上传 4/4：取消并清理会话。
    route_add(http::Method::Delete, "/api/videos/uploads/:id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string upload_id =
                       params.count("id") != 0 ? params.at("id") : std::string();
                   if (!ValidUploadId(upload_id)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_upload_id");
                   }
                   const std::string dir = m_data_dir + "/tmp/uploads/" + upload_id;
                   const auto meta = ReadKeyValueFile(dir + "/meta.txt");
                   if (meta.empty()) {
                       return ErrorJson(http::Status::NotFound, "upload_not_found");
                   }
                   const std::int64_t owner = std::strtoll(meta.at("user_id").c_str(), nullptr, 10);
                   if (owner != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden");
                   }
                   std::error_code ec;
                   fs::remove_all(dir, ec);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"upload_id\":\"" + upload_id + "\"}");
               });

    // ---------------- 评论（S4.1 + 敏感词） ----------------

    route_add(http::Method::Post, "/api/videos/:id/comments",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto limit = m_auth.AllowComment(auth->user_id);
                   if (!limit.allowed) {
                       return TooMany(limit.retry_after);
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   {
                       // H56 P1-2：写入口先判视频状态；已删/未发布对作者也一律 404。
                       // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                       const auto target = GetVideoForRequest(dao(), video_id, &*auth);
                       if (!target) {
                           return ErrorJson(http::Status::NotFound, "video_not_found",
                                            "视频不存在或已下架，无法评论");
                       }
                       if (target->status == "deleted") {
                           return ErrorJson(http::Status::NotFound, "video_not_found",
                                            "视频已删除，无法评论");
                       }
                       if (target->status != "published") {
                           return ErrorJson(http::Status::NotFound, "video_not_found",
                                            "视频未发布，无法评论");
                       }
                       if (!VideoVisibleToViewer(dao(), *target, &*auth)) {
                           return ErrorJson(http::Status::NotFound, "video_not_found",
                                            "视频不可见，无法评论");
                       }
                       if (dao().IsBlocked(auth->user_id, target->author_id)) {
                           return ErrorJson(http::Status::Forbidden, "blocked",
                                            "你与该用户存在拉黑关系，无法评论");
                       }
                   }
                   const std::string content = Trim(JsonField(request.body, "content"));
                   const int length = Utf8Length(content);
                   if (length < 1 || length > 200) {
                       return ErrorJson(http::Status::BadRequest, "invalid_content",
                                        "评论需 1-200 个字符");
                   }
                   const std::string word = SensitiveWord(content);
                   if (!word.empty()) {
                       return ErrorJson(http::Status::UnprocessableEntity,
                                        "sensitive_word",
                                        "评论包含敏感词：" + word);
                   }
                   const std::int64_t parent_id =
                       JsonInt(request.body, "reply_to",
                               JsonInt(request.body, "parent_id", 0));
                   if (auto recent = dao().FindRecentComment(video_id, auth->user_id,
                                                             content, 60)) {
                       return Json(http::Status::Ok,
                                   "{\"deduplicated\":true,\"comment\":" +
                                       ToJson(*recent) + "}");
                   }
                   std::string error;
                   const auto comment = dao().AddComment(video_id, auth->user_id,
                                                         parent_id, content, &error);
                   if (!comment) {
                       const http::Status status =
                           error == "video_not_found" ? http::Status::NotFound
                                                      : http::Status::BadRequest;
                       return ErrorJson(status,
                                        error.empty() ? "comment_failed" : error, "");
                   }
                   // H47：解析 @昵称并给被提及者写 mention 通知；找不到昵称忽略。
                   // 自己 @ 自己不通知；通知失败不影响评论写入。
                   const std::vector<User> mention_users = dao().ListUsers(200, 0);
                   for (const std::int64_t mentioned :
                        ParseMentionUserIds(content, mention_users)) {
                       if (mentioned == auth->user_id) {
                           continue;
                       }
                       dao().AddNotification(
                           mentioned, "mention", auth->user_id, video_id,
                           "在评论里提到了你：" + Utf8Prefix(content, 30));
                   }
                   const auto video = dao().GetVideo(video_id);
                   return Json(http::Status::Created,
                               "{\"deduplicated\":false,\"comment\":" +
                                   ToJson(*comment) + ",\"comment_count\":" +
                                   (video ? std::to_string(video->comment_count)
                                          : std::string("null")) +
                                   "}");
               });

    // ---------------- 收藏（S4.1 幂等） ----------------

    route_add(http::Method::Post, "/api/videos/:id/favorite",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                   const auto target = GetVideoForRequest(dao(), video_id, &*auth);
                   if (!target || !VideoVisibleToViewer(dao(), *target, &*auth)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   bool created = false;
                   std::string error;
                   if (!dao().AddFavorite(auth->user_id, video_id, &created, &error)) {
                       return ErrorJson(http::Status::NotFound, "favorite_failed",
                                        error.empty() ? "视频不存在" : error);
                   }
                   const auto video = dao().GetVideo(video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"created\":" +
                                   std::string(created ? "true" : "false") +
                                   ",\"favorited\":true,\"favorite_count\":" +
                                   (video ? std::to_string(video->favorite_count)
                                          : std::string("null")) +
                                   "}");
               });

    route_add(http::Method::Delete, "/api/videos/:id/favorite",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                   const auto target = GetVideoForRequest(dao(), video_id, &*auth);
                   if (!target || !VideoVisibleToViewer(dao(), *target, &*auth)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   bool removed = false;
                   std::string error;
                   if (!dao().RemoveFavorite(auth->user_id, video_id, &removed, &error)) {
                       return ErrorJson(http::Status::InternalError, "unfavorite_failed", error);
                   }
                   const auto video = dao().GetVideo(video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"removed\":" +
                                   std::string(removed ? "true" : "false") +
                                   ",\"favorited\":false,\"favorite_count\":" +
                                   (video ? std::to_string(video->favorite_count)
                                          : std::string("null")) +
                                   "}");
               });

    route_add(http::Method::Get, "/api/users/me/favorites",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 20));
                   const auto before = QueryInt(request, "before_id", 0);
                   return Json(http::Status::Ok,
                               VideoListJson(dao().ListFavorites(auth->user_id, limit,
                                                                 before)));
               });

    // ---------------- 视频合集（H48） ----------------
    // 语义：合集 = 多视频 + 顺序 + 标题/描述的公开陈列；收藏 = 单视频布尔。
    // 读接口匿名可访问（他人主页只读）；写接口要求登录且必须是合集 owner。

    route_add(http::Method::Get, "/api/collections",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   std::int64_t user_id = QueryInt(request, "user_id", 0);
                   if (user_id <= 0 && auth) {
                       user_id = auth->user_id;
                   }
                   if (user_id <= 0) {
                       return ErrorJson(http::Status::BadRequest, "invalid_user",
                                        "缺少 user_id");
                   }
                   const std::int64_t viewer_id =
                       auth ? auth->user_id : 0;
                   const auto items =
                       dao().ListCollections(user_id, viewer_id);
                   std::string body = "{\"count\":" +
                                      std::to_string(items.size()) +
                                      ",\"user_id\":" + std::to_string(user_id) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < items.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += CollectionJson(items[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Post, "/api/collections",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string title =
                       Trim(JsonField(request.body, "title"));
                   const std::string description =
                       Trim(JsonField(request.body, "description"));
                   const int title_length = Utf8Length(title);
                   if (title_length < 1 || title_length > 30) {
                       return ErrorJson(http::Status::BadRequest, "invalid_title",
                                        "合集标题需 1-30 个字符");
                   }
                   if (Utf8Length(description) > 200) {
                       return ErrorJson(http::Status::BadRequest,
                                        "invalid_description",
                                        "合集描述最多 200 个字符");
                   }
                   const std::string word =
                       SensitiveWord(title + " " + description);
                   if (!word.empty()) {
                       return ErrorJson(http::Status::UnprocessableEntity,
                                        "sensitive_word",
                                        "合集内容包含敏感词：" + word);
                   }
                   std::string error;
                   const auto collection = dao().CreateCollection(
                       auth->user_id, title, description, &error);
                   if (!collection) {
                       return ErrorJson(http::Status::InternalError,
                                        "create_failed",
                                        error.empty() ? "创建合集失败" : error);
                   }
                   return Json(http::Status::Created,
                               "{\"collection\":" + CollectionJson(*collection) +
                                   "}");
               });

    route_add(http::Method::Get, "/api/collections/:id",
               [this](const http::Request& request, const PathParams& params) {
                   const std::int64_t collection_id = ParamInt(params, "id");
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   const std::int64_t viewer_id =
                       auth ? auth->user_id : 0;
                   const auto collection =
                       dao().GetCollection(collection_id, viewer_id);
                   if (!collection) {
                       return ErrorJson(http::Status::NotFound,
                                        "collection_not_found", "合集不存在");
                   }
                   const bool is_owner =
                       auth && auth->user_id == collection->user_id;
                   const auto videos =
                       dao().ListCollectionVideos(collection_id, viewer_id);
                   const auto owner = dao().GetUser(collection->user_id);
                   std::string body = "{\"collection\":" +
                                      CollectionJson(*collection) +
                                      ",\"is_owner\":" +
                                      (is_owner ? "true" : "false") +
                                      ",\"owner\":" +
                                      (owner ? ToJson(*owner) : "null") +
                                      ",\"count\":" +
                                      std::to_string(videos.size()) +
                                      ",\"videos\":[";
                   for (std::size_t i = 0; i < videos.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += VideoJson(videos[i], false);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Post, "/api/collections/:id/videos",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t collection_id = ParamInt(params, "id");
                   const auto collection =
                       dao().GetCollection(collection_id, auth->user_id);
                   if (!collection) {
                       return ErrorJson(http::Status::NotFound,
                                        "collection_not_found", "合集不存在");
                   }
                   if (collection->user_id != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "只能管理自己的合集");
                   }
                   const std::int64_t video_id =
                       JsonInt(request.body, "video_id", 0);
                   if (video_id <= 0) {
                       return ErrorJson(http::Status::BadRequest,
                                        "invalid_video_id", "缺少 video_id");
                   }
                   bool added = false;
                   std::string error;
                   // H56 P2-1：以合集 owner 视角校验可见性，不能把他人私密
                   // 视频加入自己的合集。
                   if (!dao().AddCollectionVideo(collection_id, video_id,
                                                 auth->user_id, &added, &error)) {
                       const http::Status status =
                           (error == "collection_not_found" ||
                            error == "video_not_found")
                               ? http::Status::NotFound
                               : http::Status::BadRequest;
                       return ErrorJson(status,
                                        error.empty() ? "add_failed" : error,
                                        "");
                   }
                   const auto fresh =
                       dao().GetCollection(collection_id, auth->user_id);
                   return Json(
                       http::Status::Ok,
                       "{\"ok\":true,\"added\":" +
                           std::string(added ? "true" : "false") +
                           ",\"video_count\":" +
                           (fresh ? std::to_string(fresh->video_count)
                                  : std::string("null")) +
                           "}");
               });

    route_add(http::Method::Delete,
               "/api/collections/:id/videos/:video_id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t collection_id = ParamInt(params, "id");
                   const auto collection =
                       dao().GetCollection(collection_id, auth->user_id);
                   if (!collection) {
                       return ErrorJson(http::Status::NotFound,
                                        "collection_not_found", "合集不存在");
                   }
                   if (collection->user_id != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "只能管理自己的合集");
                   }
                   const std::int64_t video_id = ParamInt(params, "video_id");
                   bool removed = false;
                   std::string error;
                   if (!dao().RemoveCollectionVideo(collection_id, video_id,
                                                     &removed, &error)) {
                       return ErrorJson(http::Status::InternalError,
                                        "remove_failed", error);
                   }
                   const auto fresh =
                       dao().GetCollection(collection_id, auth->user_id);
                   return Json(
                       http::Status::Ok,
                       "{\"ok\":true,\"removed\":" +
                           std::string(removed ? "true" : "false") +
                           ",\"video_count\":" +
                           (fresh ? std::to_string(fresh->video_count)
                                  : std::string("null")) +
                           "}");
               });

    // H49：删除合集（H48 的 P2 缺口——空合集无法删除）。仅 owner；
    // 同事务先删 collection_videos 再删 collections，返回 {deleted:true}。
    route_add(http::Method::Delete, "/api/collections/:id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t collection_id = ParamInt(params, "id");
                   bool deleted = false;
                   std::string error;
                   if (!dao().DeleteCollection(collection_id, auth->user_id,
                                               &deleted, &error)) {
                       if (error == "collection_not_found") {
                           return ErrorJson(http::Status::NotFound, error,
                                            "合集不存在");
                       }
                       if (error == "forbidden") {
                           return ErrorJson(http::Status::Forbidden, error,
                                            "只能删除自己的合集");
                       }
                       return ErrorJson(http::Status::InternalError,
                                        "delete_failed",
                                        error.empty() ? "删除失败" : error);
                   }
                   return Json(http::Status::Ok,
                               "{\"deleted\":" +
                                   std::string(deleted ? "true" : "false") + "}");
               });

    // ---------------- 通知已读 ----------------

    route_add(http::Method::Get, "/api/notifications",
               [this](const http::Request& request, const PathParams&) {
                   std::int64_t user_id = QueryInt(request, "user_id", 0);
                   if (auto auth = m_auth.Authenticate(Header(request, "authorization"))) {
                       user_id = auth->user_id;
                   }
                   if (user_id <= 0) {
                       return Unauthorized();
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 30));
                   const auto before = QueryInt(request, "before_id", 0);
                   const NotificationPage page =
                       dao().ListNotifications(user_id, limit, before);
                   std::string body =
                       "{\"count\":" + std::to_string(page.items.size()) +
                       ",\"unread\":" + std::to_string(page.unread) + ",\"items\":[";
                   for (std::size_t i = 0; i < page.items.size(); ++i) {
                       if (i != 0) body += ',';
                       std::string item_body = ToJson(page.items[i]);
                       // H49：只有弹幕 @ 通知带 danmaku_id；评论 @ 与其它通知保持
                       // 原 JSON（不新增字段，旧前端/旧断言无感）。
                       if (page.items[i].type == "mention") {
                           const std::int64_t danmaku_id =
                               dao().NotificationDanmakuId(page.items[i].id);
                           if (danmaku_id > 0) {
                               item_body.pop_back();  // 去掉结尾 '}'
                               item_body += ",\"danmaku_id\":" +
                                            std::to_string(danmaku_id) + "}";
                           }
                       }
                       body += item_body;
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Post, "/api/notifications/read-all",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int updated = dao().MarkAllNotificationsRead(auth->user_id);
                   if (updated < 0) {
                       return ErrorJson(http::Status::InternalError, "mark_read_failed",
                                        dao().LastError());
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"updated\":" + std::to_string(updated) +
                                   ",\"unread\":0}");
               });

    route_add(http::Method::Post, "/api/notifications/:id/read",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t notification_id = ParamInt(params, "id");
                   if (!dao().MarkNotificationRead(notification_id, auth->user_id)) {
                       return ErrorJson(http::Status::NotFound, "notification_not_found",
                                        "通知不存在或不属于当前用户");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"id\":" + std::to_string(notification_id) +
                                   ",\"unread\":" +
                                   std::to_string(dao().UnreadNotifications(auth->user_id)) +
                                   "}");
               });

    // ---------------- 资料编辑（S9.2 只能改自己） ----------------

    route_add(http::Method::Patch, "/api/users/me",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto current = dao().GetUser(auth->user_id);
                   if (!current) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   std::string nickname = current->nickname;
                   std::string avatar = current->avatar_path;
                   std::string bio = current->bio;
                   if (JsonHasKey(request.body, "nickname")) {
                       nickname = Trim(JsonField(request.body, "nickname"));
                       if (!ValidNickname(nickname)) {
                           return ErrorJson(http::Status::BadRequest, "invalid_nickname",
                                            "昵称需 2-20 个字符");
                       }
                       if (dao().NicknameExists(nickname, auth->user_id)) {
                           return ErrorJson(http::Status::Conflict, "nickname_taken",
                                            "昵称已被占用");
                       }
                   }
                   if (JsonHasKey(request.body, "avatar")) {
                       avatar = Trim(JsonField(request.body, "avatar"));
                       if (avatar.size() > 300 || !SafeRelativePath(avatar)) {
                           return ErrorJson(http::Status::BadRequest, "invalid_avatar",
                                            "头像路径非法");
                       }
                   }
                   if (JsonHasKey(request.body, "bio")) {
                       bio = Trim(JsonField(request.body, "bio"));
                       if (Utf8Length(bio) > 200) {
                           return ErrorJson(http::Status::BadRequest, "invalid_bio",
                                            "简介最多 200 字");
                       }
                   }
                   std::string error;
                   if (!dao().UpdateProfile(auth->user_id, nickname, avatar, bio, &error)) {
                       return ErrorJson(http::Status::InternalError, "update_failed", error);
                   }
                   const auto updated = dao().GetUser(auth->user_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"user\":" +
                                   (updated ? ToJson(*updated) : std::string("null")) + "}");
               });

    // ---------------- 点赞/关注（改为必须登录） ----------------

    route_add(http::Method::Post, "/api/videos/:id/like",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto video_id = ParamInt(params, "id");
                   // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                   const auto target = GetVideoForRequest(dao(), video_id, &*auth);
                   if (!target || !VideoVisibleToViewer(dao(), *target, &*auth)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   if (!dao().AddLike(auth->user_id, video_id)) {
                       return ErrorJson(http::Status::InternalError, "like_failed",
                                        dao().LastError());
                   }
                   const auto video = dao().GetVideo(video_id);
                   return Json(http::Status::Ok,
                               std::string("{\"ok\":true,\"like_count\":") +
                                   (video ? std::to_string(video->like_count) : "null") + "}");
               });

    route_add(http::Method::Delete, "/api/videos/:id/like",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto video_id = ParamInt(params, "id");
                   // H56 P1-3：owner 可见自己的 private（他人/游客仍 404）。
                   const auto target = GetVideoForRequest(dao(), video_id, &*auth);
                   if (!target || !VideoVisibleToViewer(dao(), *target, &*auth)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   if (!dao().RemoveLike(auth->user_id, video_id)) {
                       return ErrorJson(http::Status::InternalError, "unlike_failed",
                                        dao().LastError());
                   }
                   const auto video = dao().GetVideo(video_id);
                   return Json(http::Status::Ok,
                               std::string("{\"ok\":true,\"liked\":false,\"like_count\":") +
                                   (video ? std::to_string(video->like_count) : "null") + "}");
               });

    route_add(http::Method::Post, "/api/users/:id/follow",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto follower = ParamInt(params, "id");
                   if (follower != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "只能用自己的账号关注");
                   }
                   const auto followee = QueryInt(request, "followee_id",
                                                  JsonInt(request.body, "followee_id", 0));
                   if (followee == 0 || followee == follower) {
                       return ErrorJson(http::Status::BadRequest, "invalid_follow_pair");
                   }
                   if (!dao().GetUser(followee)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   if (!dao().AddFollow(follower, followee)) {
                       return ErrorJson(http::Status::InternalError, "follow_failed",
                                        dao().LastError());
                   }
                   return Json(http::Status::Ok, "{\"ok\":true,\"following\":true}");
               });

    // BUG-2：取消关注（幂等）。与 POST /api/users/:id/follow 对称，
    // 供前端「已关注」按钮点击后真正删除 follows 行。
    route_add(http::Method::Delete, "/api/users/:id/follow",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto follower = ParamInt(params, "id");
                   if (follower != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "只能取消自己的关注");
                   }
                   const auto followee = QueryInt(request, "followee_id",
                                                  JsonInt(request.body, "followee_id", 0));
                   if (followee == 0 || followee == follower) {
                       return ErrorJson(http::Status::BadRequest, "invalid_follow_pair");
                   }
                   bool removed = false;
                   if (!dao().RemoveFollow(follower, followee, &removed)) {
                       return ErrorJson(http::Status::InternalError, "unfollow_failed",
                                        dao().LastError());
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"following\":false,\"removed\":" +
                                   std::string(removed ? "true" : "false") + "}");
               });

    // ================= 本轮（C）：1.4 账号安全 / 1.5 注销 =================

    route_add(http::Method::Put, "/api/auth/password",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string old_password =
                       JsonField(request.body, "old_password");
                   const std::string new_password =
                       JsonField(request.body, "new_password");
                   if (old_password.empty() || new_password.empty()) {
                       return ErrorJson(http::Status::BadRequest, "missing_fields",
                                        "old_password 与 new_password 都不能为空");
                   }
                   if (!ValidPassword(new_password)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_password",
                                        "新密码需 6-72 个字符");
                   }
                   if (old_password == new_password) {
                       return ErrorJson(http::Status::BadRequest, "same_password",
                                        "新密码不能与旧密码相同");
                   }
                   const auto user = dao().GetUser(auth->user_id);
                   if (!user) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   User account;
                   std::string hash;
                   if (!dao().GetAccount(user->username, &account, &hash)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   if (!VerifyPassword(old_password, hash)) {
                       return ErrorJson(http::Status::Forbidden, "invalid_old_password",
                                        "旧密码不正确");
                   }
                   if (!dao().UpdatePassword(auth->user_id,
                                             MakePasswordHash(new_password))) {
                       return ErrorJson(http::Status::InternalError, "update_failed",
                                        dao().LastError());
                   }
                   // 关键验收：改密后旧 token（含当前这个）全部失效，需重新登录。
                   m_auth.RevokeUserTokens(auth->user_id);
                   dao().AddAuditLog(auth->user_id, "change_password", "user",
                                     auth->user_id, "self_service");
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"reauth_required\":true}");
               });

    route_add(http::Method::Post, "/api/auth/logout-all",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   m_auth.RevokeUserTokens(auth->user_id);
                   dao().AddAuditLog(auth->user_id, "logout_all", "user",
                                     auth->user_id, "all_devices");
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"revoked\":\"all\","
                               "\"reauth_required\":true}");
               });

    route_add(http::Method::Post, "/api/auth/delete-account",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string password = JsonField(request.body, "password");
                   if (password.empty()) {
                       return ErrorJson(http::Status::BadRequest, "missing_password",
                                        "注销需要输入密码确认");
                   }
                   const auto user = dao().GetUser(auth->user_id);
                   if (!user) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   User account;
                   std::string hash;
                   const bool found = dao().GetAccount(user->username, &account, &hash);
                   if (!found || !VerifyPassword(password, hash)) {
                       return ErrorJson(http::Status::Forbidden, "invalid_password",
                                        "密码不正确");
                   }
                   const std::int64_t now = NowSeconds();
                   if (!dao().SoftDeleteUser(auth->user_id)) {
                       return ErrorJson(http::Status::InternalError, "delete_failed",
                                        dao().LastError());
                   }
                   m_auth.RevokeUserTokens(auth->user_id);
                   dao().AddAuditLog(auth->user_id, "delete_account", "user",
                                     auth->user_id, "soft_delete");
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"status\":\"deleted\",\"deleted_at\":" +
                                   std::to_string(now) + ",\"grace_days\":30,"
                                   "\"restore_before\":" +
                                   std::to_string(now + 30 * 86400) + "}");
               });

    // ================= 本轮（C）：7.2–7.5 隐私 =================

    route_add(http::Method::Get, "/api/users/me/privacy",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   Dao::PrivacySettings privacy;
                   if (!dao().GetPrivacy(auth->user_id, &privacy)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   return Json(http::Status::Ok,
                               "{\"privacy\":" + PrivacyJson(privacy) + "}");
               });

    route_add(http::Method::Put, "/api/users/me/privacy",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   bool changed = false;
                   if (JsonHasKey(request.body, "likes_visible")) {
                       const bool visible = CJsonBool(request.body, "likes_visible", true);
                       if (!dao().SetLikesVisible(auth->user_id, visible)) {
                           return ErrorJson(http::Status::InternalError, "update_failed",
                                            dao().LastError());
                       }
                       changed = true;
                   }
                   if (JsonHasKey(request.body, "default_visibility")) {
                       const std::string visibility =
                           Trim(JsonField(request.body, "default_visibility"));
                       if (visibility != "public" && visibility != "followers" &&
                           visibility != "private") {
                           return ErrorJson(http::Status::BadRequest,
                                            "invalid_visibility",
                                            "可见性只支持 public/followers/private");
                       }
                       if (!dao().SetDefaultVisibility(auth->user_id, visibility)) {
                           return ErrorJson(http::Status::InternalError, "update_failed",
                                            dao().LastError());
                       }
                       changed = true;
                   }
                   if (!changed) {
                       return ErrorJson(http::Status::BadRequest, "no_changes",
                                        "没有可更新的隐私字段");
                   }
                   Dao::PrivacySettings privacy;
                   if (!dao().GetPrivacy(auth->user_id, &privacy)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"privacy\":" + PrivacyJson(privacy) + "}");
               });

    route_add(http::Method::Put, "/api/videos/:id/pin",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto video_id = ParamInt(params, "id");
                   const bool pinned = CJsonBool(request.body, "pinned", true);
                   std::string error;
                   if (!dao().SetVideoPinned(video_id, auth->user_id, pinned, &error)) {
                       if (error == "forbidden") {
                           return ErrorJson(http::Status::Forbidden, "forbidden",
                                            "只能置顶自己的作品");
                       }
                       if (error == "pin_limit") {
                           return ErrorJson(http::Status::Conflict, "pin_limit",
                                            "最多置顶 3 个作品，请先取消一个");
                       }
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"video_id\":" +
                                   std::to_string(video_id) + ",\"pinned\":" +
                                   (pinned ? "true" : "false") + "}");
               });

    route_add(http::Method::Put, "/api/videos/:id/visibility",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto video_id = ParamInt(params, "id");
                   const std::string visibility =
                       Trim(JsonField(request.body, "visibility"));
                   if (visibility != "public" && visibility != "followers" &&
                       visibility != "private") {
                       return ErrorJson(http::Status::BadRequest, "invalid_visibility",
                                        "可见性只支持 public/followers/private");
                   }
                   std::string error;
                   if (!dao().SetVideoVisibility(video_id, auth->user_id, visibility,
                                                 &error)) {
                       if (error == "forbidden") {
                           return ErrorJson(http::Status::Forbidden, "forbidden",
                                            "只能修改自己作品的可见性");
                       }
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"video_id\":" +
                                   std::to_string(video_id) + ",\"visibility\":\"" +
                                   JsonEscape(visibility) + "\"}");
               });

    route_add(http::Method::Get, "/api/users/:id/videos",
               [this](const http::Request& request, const PathParams& params) {
                   const auto user_id = ParamInt(params, "id");
                   if (!dao().GetUser(user_id)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   const bool is_self = auth && auth->user_id == user_id;
                   const auto rows = dao().ListUserVideos(
                       user_id, auth ? auth->user_id : 0, is_self,
                       LimitOf(request, 60, 200));
                   std::string body = "{\"count\":" + std::to_string(rows.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < rows.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += UserVideoJson(rows[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Get, "/api/users/:id/likes",
               [this](const http::Request& request, const PathParams& params) {
                   const auto user_id = ParamInt(params, "id");
                   Dao::PrivacySettings privacy;
                   if (!dao().GetPrivacy(user_id, &privacy)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   const bool is_self = auth && auth->user_id == user_id;
                   if (!is_self && !privacy.likes_visible) {
                       return ErrorJson(http::Status::Forbidden, "likes_private",
                                        "该用户设置了「喜欢」列表仅自己可见");
                   }
                   const auto items = dao().ListUserLikes(user_id, LimitOf(request, 60, 200));
                   std::string body = "{\"likes_visible\":" +
                                      std::string(privacy.likes_visible ? "true" : "false") +
                                      ",\"count\":" + std::to_string(items.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < items.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += VideoJson(items[i], false);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Get, "/api/users/:id/followers",
               [this](const http::Request& request, const PathParams& params) {
                   const auto user_id = ParamInt(params, "id");
                   if (!dao().GetUser(user_id)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   const auto users = dao().ListFollowers(
                       user_id, LimitOf(request, 30, 100),
                       QueryInt(request, "before_id", 0));
                   return Json(http::Status::Ok, ListJson(users));
               });

    route_add(http::Method::Get, "/api/users/:id/following",
               [this](const http::Request& request, const PathParams& params) {
                   const auto user_id = ParamInt(params, "id");
                   if (!dao().GetUser(user_id)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   const auto users = dao().ListFollowing(
                       user_id, LimitOf(request, 30, 100),
                       QueryInt(request, "before_id", 0));
                   return Json(http::Status::Ok, ListJson(users));
               });

    route_add(http::Method::Delete, "/api/users/me/followers/:id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto follower_id = ParamInt(params, "id");
                   if (follower_id <= 0 || follower_id == auth->user_id) {
                       return ErrorJson(http::Status::BadRequest, "invalid_follower");
                   }
                   bool removed = false;
                   if (!dao().RemoveFollower(auth->user_id, follower_id, &removed)) {
                       return ErrorJson(http::Status::InternalError, "remove_failed",
                                        dao().LastError());
                   }
                   if (!removed) {
                       return ErrorJson(http::Status::NotFound, "follower_not_found",
                                        "该用户不在你的粉丝列表中");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"removed_follower_id\":" +
                                   std::to_string(follower_id) + "}");
               });

    // ================= 本轮（C）：10.1–10.5 运营后台 =================

    route_add(http::Method::Get, "/api/admin/users",
               [this](const http::Request& request, const PathParams&) {
                   std::optional<TokenView> admin;
                   http::Response denied;
                   if (!AdminCheck(m_auth, dao(), request, &admin, &denied)) {
                       return denied;
                   }
                   const int limit = LimitOf(request, 20, 100);
                   const std::int64_t offset = QueryInt(request, "offset", 0);
                   const std::string query = Trim(request.query_value("q"));
                   std::int64_t total = 0;
                   const auto rows = dao().ListUsersForAdmin(
                       limit, static_cast<int>(offset), query, &total);
                   std::string body = "{\"total\":" + std::to_string(total) +
                                      ",\"count\":" + std::to_string(rows.size()) +
                                      ",\"offset\":" + std::to_string(offset) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < rows.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += AdminUserJson(rows[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Post, "/api/admin/users/:id/ban",
               [this](const http::Request& request, const PathParams& params) {
                   std::optional<TokenView> admin;
                   http::Response denied;
                   if (!AdminCheck(m_auth, dao(), request, &admin, &denied)) {
                       return denied;
                   }
                   const auto target = ParamInt(params, "id");
                   if (target == admin->user_id) {
                       return ErrorJson(http::Status::BadRequest, "cannot_ban_self",
                                        "不能封禁自己");
                   }
                   const auto user = dao().GetUser(target);
                   if (!user) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   if (user->status == "deleted") {
                       return ErrorJson(http::Status::Conflict, "account_deleted",
                                        "已注销账号不能封禁/解封");
                   }
                   const bool banned = CJsonBool(request.body, "banned", true);
                   const std::string reason = Trim(JsonField(request.body, "reason"));
                   std::string error;
                   if (!dao().SetUserStatus(target, banned ? "banned" : "active",
                                            &error)) {
                       return ErrorJson(http::Status::InternalError, "ban_failed", error);
                   }
                   if (banned) {
                       // P1（H52）：封禁立即吊销该用户全部 token（epoch 递增），
                       // 旧 token 不再可用；解封后需重新登录，无法复活旧 token。
                       m_auth.RevokeUserTokens(target);
                   }
                   dao().AddAuditLog(admin->user_id,
                                     banned ? "ban_user" : "unban_user", "user",
                                     target, reason);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"user_id\":" + std::to_string(target) +
                                   ",\"status\":\"" +
                                   (banned ? "banned" : "active") + "\"}");
               });

    route_add(http::Method::Get, "/api/admin/videos",
               [this](const http::Request& request, const PathParams&) {
                   std::optional<TokenView> admin;
                   http::Response denied;
                   if (!AdminCheck(m_auth, dao(), request, &admin, &denied)) {
                       return denied;
                   }
                   const int limit = LimitOf(request, 20, 100);
                   const std::int64_t offset = QueryInt(request, "offset", 0);
                   std::string filter = Trim(request.query_value("filter"));
                   if (filter != "taken_down" && filter != "published") {
                       filter.clear();
                   }
                   std::int64_t total = 0;
                   const auto rows = dao().ListVideosForAdmin(
                       limit, static_cast<int>(offset), filter, &total);
                   std::string body = "{\"total\":" + std::to_string(total) +
                                      ",\"count\":" + std::to_string(rows.size()) +
                                      ",\"offset\":" + std::to_string(offset) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < rows.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += AdminVideoJson(rows[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Post, "/api/admin/videos/:id/take-down",
               [this](const http::Request& request, const PathParams& params) {
                   std::optional<TokenView> admin;
                   http::Response denied;
                   if (!AdminCheck(m_auth, dao(), request, &admin, &denied)) {
                       return denied;
                   }
                   const auto video_id = ParamInt(params, "id");
                   const bool down = CJsonBool(request.body, "taken_down", true);
                   const std::string reason = Trim(JsonField(request.body, "reason"));
                   std::string error;
                   if (!dao().SetVideoTakenDown(video_id, down, &error)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found",
                                        error);
                   }
                   dao().AddAuditLog(admin->user_id,
                                     down ? "take_down_video" : "restore_video",
                                     "video", video_id, reason);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"video_id\":" +
                                   std::to_string(video_id) + ",\"taken_down\":" +
                                   (down ? "true" : "false") + "}");
               });

    route_add(http::Method::Get, "/api/admin/stats",
               [this](const http::Request& request, const PathParams&) {
                   std::optional<TokenView> admin;
                   http::Response denied;
                   if (!AdminCheck(m_auth, dao(), request, &admin, &denied)) {
                       return denied;
                   }
                   const auto stats = dao().GetAdminStats();
                   const auto daily = dao().GetDailyStats(7);
                   return Json(http::Status::Ok, StatsJson(stats, daily));
               });

    route_add(http::Method::Get, "/api/admin/audit",
               [this](const http::Request& request, const PathParams&) {
                   std::optional<TokenView> admin;
                   http::Response denied;
                   if (!AdminCheck(m_auth, dao(), request, &admin, &denied)) {
                       return denied;
                   }
                   const int limit = LimitOf(request, 20, 100);
                   const std::int64_t offset = QueryInt(request, "offset", 0);
                   std::int64_t total = 0;
                   const auto logs = dao().ListAuditLogs(
                       limit, static_cast<int>(offset), &total);
                   std::string body = "{\"total\":" + std::to_string(total) +
                                      ",\"count\":" + std::to_string(logs.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < logs.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += AuditJson(logs[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Post, "/api/events",
               [this](const http::Request& request, const PathParams&) {
                   const std::string event = Trim(JsonField(request.body, "event"));
                   const std::string target = Trim(JsonField(request.body, "target"));
                   if (!ValidEventName(event)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_event",
                                        "event 需为 expose/click/play/complete/"
                                        "like/comment/share/follow/favorite 等");
                   }
                   if (target.size() > 200) {
                       return ErrorJson(http::Status::BadRequest, "invalid_target",
                                        "target 最多 200 个字符");
                   }
                   std::int64_t user_id = 0;
                   if (const auto auth =
                           m_auth.Authenticate(Header(request, "authorization"))) {
                       user_id = auth->user_id;
                   }
                   const std::int64_t ts = JsonInt(request.body, "ts", 0);
                   if (!dao().AddEvent(user_id, event, target, ts)) {
                       return ErrorJson(http::Status::InternalError, "event_failed",
                                        dao().LastError());
                   }
                   // F2：play 埋点同时驱动真实播放量；target 形如 video:92。
                   // 手写十进制解析（不引入 strtoll），非法 target 只记埋点不计数。
                   std::int64_t play_count = 0;
                   if (event == "play" && target.size() > 6 &&
                       target.compare(0, 6, "video:") == 0) {
                       std::int64_t video_id = 0;
                       bool digits = true;
                       for (std::size_t i = 6; i < target.size(); ++i) {
                           const char ch = target[i];
                           if (ch < '0' || ch > '9') {
                               digits = false;
                               break;
                           }
                           video_id = video_id * 10 + (ch - '0');
                       }
                       if (digits && video_id > 0) {
                           play_count = dao().IncrementPlayCount(video_id);
                       }
                   }
                   std::string body = "{\"ok\":true,\"event\":\"" +
                                      JsonEscape(event) + "\",\"user_id\":" +
                                      std::to_string(user_id);
                   if (play_count > 0) {
                       body += ",\"play_count\":" + std::to_string(play_count);
                   }
                   body += "}";
                   return Json(http::Status::Created, std::move(body));
               });

    route_add(http::Method::Get, "/api/ab/variant",
               [this](const http::Request& request, const PathParams&) {
                   std::string key;
                   if (const auto auth =
                           m_auth.Authenticate(Header(request, "authorization"))) {
                       key = "u" + std::to_string(auth->user_id);
                   } else {
                       const std::int64_t explicit_id = QueryInt(request, "user_id", 0);
                       key = explicit_id > 0
                                 ? "u" + std::to_string(explicit_id)
                                 : "anon-" + ClientKey(request);
                   }
                   const AbVariant ab = AssignAbVariant(key);
                   return Json(http::Status::Ok,
                               "{\"experiment\":\"feed_rank_v1\",\"bucket\":" +
                                   std::to_string(ab.bucket) + ",\"variant\":\"" +
                                   ab.variant + "\",\"user_key\":\"" +
                                   JsonEscape(ab.user_key) + "\"}");
               });


    // ================= 本轮：2.6 编辑/删除/回收站 =================

    route_add(http::Method::Patch, "/api/videos/:id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   const auto video = dao().GetVideo(video_id);
                   if (!video) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   if (video->author_id != auth->user_id) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "只能编辑自己的视频");
                   }
                   if (video->status == "deleted") {
                       return ErrorJson(http::Status::Conflict, "video_deleted",
                                        "视频已在回收站，请先恢复");
                   }
                   const bool has_title = JsonHasKey(request.body, "title");
                   const bool has_tags = JsonHasKey(request.body, "tags");
                   if (!has_title && !has_tags) {
                       return ErrorJson(http::Status::BadRequest, "no_fields",
                                        "请提供 title 或 tags");
                   }
                   std::string title = video->title;
                   if (has_title) {
                       title = Trim(JsonField(request.body, "title"));
                       if (!ValidTitle(title)) {
                           return ErrorJson(http::Status::BadRequest, "invalid_title",
                                            "标题需 2-100 个字符");
                       }
                   }
                   std::vector<std::string> tags = video->tags;
                   if (has_tags) {
                       tags = JsonStringArray(request.body, "tags");
                       if (tags.empty()) {
                           tags = ParseTags(JsonField(request.body, "tags"));
                       }
                       if (tags.empty() || tags.size() > 5) {
                           return ErrorJson(http::Status::BadRequest, "invalid_tags",
                                            "标签需 1-5 个");
                       }
                       for (const std::string& tag : tags) {
                           const int length = Utf8Length(tag);
                           if (length < 1 || length > 20) {
                               return ErrorJson(http::Status::BadRequest,
                                                "invalid_tag_length",
                                                "单个标签需 1-20 个字符");
                           }
                       }
                   }
                   std::string error;
                   if (!dao().UpdateVideoMeta(video_id, auth->user_id, title, tags,
                                              &error)) {
                       const http::Status status =
                           error == "forbidden" ? http::Status::Forbidden
                           : error == "video_not_found" ? http::Status::NotFound
                                                        : http::Status::InternalError;
                       return ErrorJson(status, error.empty() ? "update_failed" : error,
                                        "编辑失败");
                   }
                   const auto updated = dao().GetVideo(video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"video\":" +
                                   (updated ? VideoJson(*updated, false)
                                            : std::string("null")) + "}");
               });

    route_add(http::Method::Delete, "/api/videos/:id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   std::string prev_status;
                   std::string error;
                   if (!dao().SoftDeleteVideo(video_id, auth->user_id, &prev_status,
                                              &error)) {
                       const http::Status status =
                           error == "forbidden" ? http::Status::Forbidden
                           : error == "video_not_found" ? http::Status::NotFound
                           : error == "already_deleted"
                               ? http::Status::Conflict
                               : http::Status::InternalError;
                       return ErrorJson(status, error.empty() ? "delete_failed" : error,
                                        "删除失败");
                   }
                   const VideoDeletionInfo deletion = dao().GetVideoDeletion(video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"status\":\"deleted\",\"prev_status\":\"" +
                                   JsonEscape(prev_status) +
                                   "\",\"deleted_at\":" +
                                   std::to_string(deletion.deleted_at) +
                                   ",\"purge_at\":" + std::to_string(deletion.purge_at) +
                                   ",\"recycle_days\":7}");
               });

    route_add(http::Method::Post, "/api/videos/:id/restore",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   std::string error;
                   if (!dao().RestoreVideo(video_id, auth->user_id, &error)) {
                       const http::Status status =
                           error == "forbidden" ? http::Status::Forbidden
                           : error == "not_in_recycle_bin" ? http::Status::NotFound
                           : error == "recycle_expired"
                               ? http::Status::Conflict
                               : http::Status::InternalError;
                       return ErrorJson(status,
                                        error.empty() ? "restore_failed" : error,
                                        "恢复失败");
                   }
                   const auto video = dao().GetVideo(video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"video\":" +
                                   (video ? VideoJson(*video, false)
                                          : std::string("null")) + "}");
               });

    route_add(http::Method::Get, "/api/users/me/recycle-bin",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 20));
                   return Json(http::Status::Ok,
                               VideoListJson(dao().ListRecycleBin(auth->user_id, limit)));
               });

    // H40：草稿箱。只按 token 本人查询，不接受 user_id 参数，避免越权读他人草稿。
    route_add(http::Method::Get, "/api/users/me/drafts",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto rows = dao().ListDrafts(
                       auth->user_id, LimitOf(request, 20, 100));
                   std::string body = "{\"count\":" + std::to_string(rows.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < rows.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += DraftVideoJson(rows[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, std::move(body));
               });

    // ================= 6.3 私信 =================

    route_add(http::Method::Post, "/api/messages",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t to_user_id = JsonInt(request.body, "to_user_id", 0);
                   if (to_user_id <= 0) {
                       return ErrorJson(http::Status::BadRequest, "invalid_to_user",
                                        "请提供 to_user_id");
                   }
                   const std::string content = Trim(JsonField(request.body, "content"));
                   const int length = Utf8Length(content);
                   if (length < 1 || length > 500) {
                       return ErrorJson(http::Status::BadRequest, "invalid_content",
                                        "私信需 1-500 个字符");
                   }
                   std::string error;
                   const auto message = dao().SendMessage(auth->user_id, to_user_id,
                                                          content, &error);
                   if (!message) {
                       const http::Status status =
                           error == "user_not_found" ? http::Status::NotFound
                           : error == "blocked" ? http::Status::Forbidden
                           : error == "cannot_message_self"
                               ? http::Status::BadRequest
                               : http::Status::InternalError;
                       return ErrorJson(status,
                                        error.empty() ? "send_failed" : error,
                                        "发送失败");
                   }
                   return Json(http::Status::Created,
                               "{\"ok\":true,\"message\":" +
                                   DirectMessageJson(*message) + "}");
               });

    route_add(http::Method::Get, "/api/messages/conversations",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 30));
                   const auto conversations =
                       dao().ListConversations(auth->user_id, limit);
                   std::string body = "{\"count\":" +
                                      std::to_string(conversations.size()) +
                                      ",\"unread\":" +
                                      std::to_string(dao().UnreadMessages(auth->user_id)) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < conversations.size(); ++i) {
                       if (i != 0) body += ',';
                       body += ConversationJson(conversations[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Get, "/api/messages/:user_id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t peer_id = ParamInt(params, "user_id");
                   const auto peer = dao().GetUser(peer_id);
                   if (!peer) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   if (dao().IsBlocked(auth->user_id, peer_id)) {
                       return ErrorJson(http::Status::Forbidden, "blocked",
                                        "你们之间存在拉黑关系，无法查看私信");
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 30));
                   const auto before_id = QueryInt(request, "before_id", 0);
                   const bool mark_read = QueryInt(request, "mark_read", 1) != 0;
                   auto messages = dao().ListMessages(auth->user_id, peer_id, limit,
                                                      before_id, mark_read);
                   std::reverse(messages.begin(), messages.end());
                   std::string body =
                       "{\"peer\":{\"id\":" + std::to_string(peer->id) +
                       ",\"nickname\":\"" + JsonEscape(peer->nickname) +
                       "\",\"avatar\":\"" + JsonEscape(peer->avatar_path) +
                       "\"},\"count\":" + std::to_string(messages.size()) +
                       ",\"unread\":" +
                       std::to_string(dao().UnreadMessages(auth->user_id)) +
                       ",\"items\":[";
                   for (std::size_t i = 0; i < messages.size(); ++i) {
                       if (i != 0) body += ',';
                       body += DirectMessageJson(messages[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Post, "/api/messages/:user_id/read",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t peer_id = ParamInt(params, "user_id");
                   dao().ListMessages(auth->user_id, peer_id, 1, 0, true);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"unread\":" +
                                   std::to_string(dao().UnreadMessages(auth->user_id)) +
                                   "}");
               });


    // ================= 6.5 直播（L1 MVP：房间 + 弹幕 + 开播状态） =================

    route_add(http::Method::Get, "/api/live/rooms",
               [this](const http::Request& request, const PathParams&) {
                   int limit = static_cast<int>(QueryInt(request, "limit", 20));
                   if (limit < 1) limit = 1;
                   if (limit > 100) limit = 100;
                   const std::int64_t ttl_ms = LiveRoomsCacheTtlMs();
                   const std::int64_t now_ms = SteadyNowMs();
                   if (ttl_ms > 0) {
                       std::string cached = g_live_rooms_cache.Get(limit, now_ms);
                       if (!cached.empty()) {
                           return Json(http::Status::Ok, std::move(cached));
                       }
                   }
                   const auto rooms = dao().ListLiveRooms(limit);
                   std::string body =
                       "{\"count\":" + std::to_string(rooms.size()) + ",\"items\":[";
                   for (std::size_t i = 0; i < rooms.size(); ++i) {
                       if (i != 0) body += ',';
                       body += LiveSessionJson(rooms[i]);
                   }
                   body += "]}";
                   if (ttl_ms > 0) {
                       g_live_rooms_cache.Put(limit, body, now_ms, ttl_ms);
                   }
                   return Json(http::Status::Ok, std::move(body));
               });

    route_add(http::Method::Post, "/api/live/rooms",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string title = Trim(JsonField(request.body, "title"));
                   const int length = Utf8Length(title);
                   if (length < 1 || length > 30) {
                       return ErrorJson(http::Status::BadRequest, "invalid_title",
                                        "直播标题需 1-30 个字符");
                   }
                   std::string error;
                   const auto session = dao().CreateLiveSession(auth->user_id, title,
                                                                &error);
                   if (!session) {
                       return ErrorJson(http::Status::InternalError,
                                        error.empty() ? "create_failed" : error,
                                        "开播失败");
                   }
                   // H37：新房间立即可见，不等待 TTL。
                   g_live_rooms_cache.Reset();
                   return Json(http::Status::Created,
                               "{\"ok\":true,\"session\":" + LiveSessionJson(*session) +
                                   "}");
               });

    route_add(http::Method::Post, "/api/live/:id/end",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t session_id = ParamInt(params, "id");
                   if (!dao().GetLiveSession(session_id)) {
                       return ErrorJson(http::Status::NotFound, "session_not_found");
                   }
                   std::string error;
                   if (!dao().EndLiveSession(session_id, auth->user_id, &error)) {
                       return ErrorJson(http::Status::Forbidden,
                                        error.empty() ? "end_failed" : error,
                                        "结束直播失败（仅主播可结束且需直播中）");
                   }
                   const auto session = dao().GetLiveSession(session_id);
                   // G1：结束直播即把 MediaMTX 录制转成回放并写 videos（失败不阻塞结束）。
                   std::int64_t replay_id = 0;
                   std::string replay_error;
                   if (session) {
                       replay_id = GenerateLiveReplay(dao(), m_data_dir, *session,
                                                      &replay_error);
                       if (replay_id == 0 && !replay_error.empty()) {
                           std::fprintf(
                               stderr,
                               "[douyin] 直播回放未生成 session=%lld: %s\n",
                               static_cast<long long>(session_id),
                               replay_error.c_str());
                       }
                   }
                   const auto refreshed = dao().GetLiveSession(session_id);
                   // H37：结束直播立即从列表消失，不等待 TTL。
                   g_live_rooms_cache.Reset();
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"has_replay\":" +
                                   std::string(replay_id > 0 ? "true" : "false") +
                                   ",\"replay_id\":" + std::to_string(replay_id) +
                                   ",\"session\":" +
                                   (refreshed ? LiveSessionJson(*refreshed)
                                              : std::string("null")) + "}");
               });

    // 主播心跳（H1 幽灵直播间）：房间页每 10s 上报一次，后端记录 last_heartbeat；
    // 查询/列表时把超过 100 分钟（6000s）没有心跳的 live 场次惰性标记为 ended。
    // 注意：刷新/关页/断网不结束直播，只有主播主动 end 或超时才结束。
    // 只有本场主播可以刷新：非主播 403、房间不存在 404、已结束 409。
    route_add(http::Method::Post, "/api/live/:id/heartbeat",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t session_id = ParamInt(params, "id");
                   std::string error;
                   if (!dao().HeartbeatLiveSession(session_id, auth->user_id,
                                                   &error)) {
                       const http::Status status =
                           error == "session_not_found"
                               ? http::Status::NotFound
                               : (error == "live_ended" ? http::Status::Conflict
                                                        : http::Status::Forbidden);
                       return ErrorJson(status,
                                        error.empty() ? "heartbeat_failed" : error,
                                        error == "live_ended" ? "直播已结束"
                                                              : "心跳失败");
                   }
                   return Json(http::Status::Ok, "{\"ok\":true}");
               });

    // 观众心跳（L2）：同用户重复 join 只刷新 last_seen，不增计数。
    route_add(http::Method::Post, "/api/live/:id/join",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t session_id = ParamInt(params, "id");
                   std::string error;
                   if (!dao().JoinLiveViewer(session_id, auth->user_id, &error)) {
                       const http::Status status =
                           error == "session_not_found"
                               ? http::Status::NotFound
                               : (error == "live_ended" ? http::Status::Conflict
                                                        : http::Status::InternalError);
                       return ErrorJson(status, error.empty() ? "join_failed" : error,
                                        error == "live_ended" ? "直播已结束"
                                                              : "加入直播失败");
                   }
                   const auto session = dao().GetLiveSession(session_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"viewer_count\":" +
                                   std::to_string(session ? LiveOnlineCount(*session) : 0) +
                                   "}");
               });

    route_add(http::Method::Get, "/api/live/:id",
               [this](const http::Request&, const PathParams& params) {
                   const auto session = dao().GetLiveSession(ParamInt(params, "id"));
                   if (!session) {
                       return ErrorJson(http::Status::NotFound, "session_not_found");
                   }
                   return Json(http::Status::Ok, LiveSessionJson(*session));
               });

    // 在线列表（L4）：60s 窗口内活跃观众，供房间页头像条与「查看全部」弹层使用。
    // 直播已结束的房间返回空列表（200），房间不存在才 404，避免观众页轮询报错。
    route_add(http::Method::Get, "/api/live/:id/viewers",
               [this](const http::Request& request, const PathParams& params) {
                   const std::int64_t session_id = ParamInt(params, "id");
                   const auto session = dao().GetLiveSession(session_id);
                   if (!session) {
                       return ErrorJson(http::Status::NotFound, "session_not_found");
                   }
                   int limit = static_cast<int>(QueryInt(request, "limit", 20));
                   if (limit < 1) limit = 1;
                   if (limit > 100) limit = 100;
                   const std::vector<LiveViewer> viewers =
                       session->status == "live"
                           ? dao().ListLiveViewers(session_id, 60, limit)
                           : std::vector<LiveViewer>{};
                   std::string body = "{\"count\":" +
                                      std::to_string(viewers.size()) +
                                      ",\"viewer_count\":" +
                                      std::to_string(LiveOnlineCount(*session)) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < viewers.size(); ++i) {
                       if (i != 0) body += ',';
                       body += LiveViewerJson(viewers[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Get, "/api/live/:id/messages",
               [this](const http::Request& request, const PathParams& params) {
                   const std::int64_t session_id = ParamInt(params, "id");
                   const std::int64_t after_id = QueryInt(request, "after_id", 0);
                   const int limit = static_cast<int>(QueryInt(request, "limit", 50));
                   const auto messages =
                       dao().ListLiveMessages(session_id, after_id, limit);
                   std::string body = "{\"count\":" + std::to_string(messages.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < messages.size(); ++i) {
                       if (i != 0) body += ',';
                       body += LiveMessageJson(messages[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Post, "/api/live/:id/messages",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth =
                       m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t session_id = ParamInt(params, "id");
                   const std::string content =
                       Trim(JsonField(request.body, "content"));
                   const int length = Utf8Length(content);
                   if (length < 1 || length > 200) {
                       return ErrorJson(http::Status::BadRequest, "invalid_content",
                                        "弹幕需 1-200 个字符");
                   }
                   std::string error;
                   const auto message = dao().SendLiveMessage(
                       session_id, auth->user_id, content, &error);
                   if (!message) {
                       const http::Status status =
                           error == "session_not_found" ? http::Status::NotFound
                           : error == "live_ended" ? http::Status::Conflict
                                                   : http::Status::InternalError;
                       return ErrorJson(status,
                                        error.empty() ? "send_failed" : error,
                                        error == "live_ended" ? "直播已结束"
                                                              : "发送失败");
                   }
                   return Json(http::Status::Created,
                               "{\"ok\":true,\"message\":" + LiveMessageJson(*message) +
                                   "}");
               });

    // ================= 6.4 免打扰（只存储 + 查询） =================

    route_add(http::Method::Get, "/api/users/me/notifications",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   return Json(http::Status::Ok,
                               NotificationSettingsJson(
                                   dao().GetNotificationSettings(auth->user_id)));
               });

    route_add(http::Method::Put, "/api/users/me/notifications",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const NotificationSettings current =
                       dao().GetNotificationSettings(auth->user_id);
                   const bool enabled = CJsonBool(request.body, "dnd_enabled",
                                                 current.dnd_enabled);
                   std::string start = Trim(JsonField(request.body, "dnd_start"));
                   std::string end = Trim(JsonField(request.body, "dnd_end"));
                   if (start.empty()) start = current.dnd_start;
                   if (end.empty()) end = current.dnd_end;
                   if (!ValidClock(start) || !ValidClock(end)) {
                       return ErrorJson(http::Status::BadRequest, "invalid_dnd",
                                        "dnd_start/dnd_end 需为 HH:MM");
                   }
                   if (start == end) {
                       return ErrorJson(http::Status::BadRequest, "invalid_dnd",
                                        "免打扰起止时间不能相同");
                   }
                   std::string error;
                   if (!dao().SaveNotificationSettings(auth->user_id, enabled, start,
                                                       end, &error)) {
                       return ErrorJson(http::Status::InternalError, "save_failed",
                                        error);
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"settings\":" +
                                   NotificationSettingsJson(
                                       dao().GetNotificationSettings(auth->user_id)) +
                                   "}");
               });

    // ================= 9.2 人审队列（仅管理员） =================

    route_add(http::Method::Get, "/api/admin/whoami",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto user = dao().GetUser(auth->user_id);
                   const bool admin = user && IsAdminAccount(user->username);
                   return Json(http::Status::Ok,
                               "{\"is_admin\":" +
                                   std::string(admin ? "true" : "false") +
                                   ",\"user_id\":" + std::to_string(auth->user_id) +
                                   ",\"username\":\"" +
                                   JsonEscape(user ? user->username : std::string()) +
                                   "\"}");
               });

    route_add(http::Method::Get, "/api/admin/review/queue",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   if (!IsAdmin(dao(), auth->user_id)) {
                       return ErrorJson(http::Status::Forbidden, "forbidden_admin",
                                        "仅管理员可访问");
                   }
                   dao().SyncReviewQueue();
                   std::string status = request.query_value("status");
                   if (status.empty()) {
                       status = "pending";
                   }
                   if (status == "all") {
                       status.clear();
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 50));
                   const auto items = dao().ListReviewQueue(status, limit);
                   std::string body = "{\"count\":" + std::to_string(items.size()) +
                                      ",\"status\":\"" + JsonEscape(status) +
                                      "\",\"items\":[";
                   for (std::size_t i = 0; i < items.size(); ++i) {
                       if (i != 0) body += ',';
                       body += ReviewItemJson(items[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Get, "/api/admin/review/reasons",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   if (!IsAdmin(dao(), auth->user_id)) {
                       return ErrorJson(http::Status::Forbidden, "forbidden_admin",
                                        "仅管理员可访问");
                   }
                   std::string body = "{\"reasons\":[";
                   for (std::size_t i = 0;
                        i < sizeof(kReviewReasonTemplates) /
                                sizeof(kReviewReasonTemplates[0]);
                        ++i) {
                       if (i != 0) body += ',';
                       body += "\"" +
                               JsonEscape(kReviewReasonTemplates[i]) + "\"";
                   }
                   body +=
                       "],\"report_reasons\":[\"porn\",\"violence\",\"infringement\","
                       "\"spam\"]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Post, "/api/admin/review/:id/approve",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   if (!IsAdmin(dao(), auth->user_id)) {
                       return ErrorJson(http::Status::Forbidden, "forbidden_admin",
                                        "仅管理员可访问");
                   }
                   const std::int64_t review_id = ParamInt(params, "id");
                   std::string error;
                   if (!dao().ReviewAction(review_id, auth->user_id, true, "", &error)) {
                       const http::Status status =
                           error == "review_not_found" ? http::Status::NotFound
                                                       : http::Status::InternalError;
                       return ErrorJson(status, error, "审核失败");
                   }
                   const auto item = dao().GetReviewItem(review_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"review\":" +
                                   (item ? ReviewItemJson(*item)
                                         : std::string("null")) + "}");
               });

    route_add(http::Method::Post, "/api/admin/review/:id/reject",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   if (!IsAdmin(dao(), auth->user_id)) {
                       return ErrorJson(http::Status::Forbidden, "forbidden_admin",
                                        "仅管理员可访问");
                   }
                   std::string reason = Trim(JsonField(request.body, "reason"));
                   if (reason.empty()) {
                       reason = "不符合社区规范";
                   }
                   if (Utf8Length(reason) > 100) {
                       return ErrorJson(http::Status::BadRequest, "invalid_reason",
                                        "驳回原因最多 100 字");
                   }
                   const std::int64_t review_id = ParamInt(params, "id");
                   std::string error;
                   if (!dao().ReviewAction(review_id, auth->user_id, false, reason,
                                           &error)) {
                       const http::Status status =
                           error == "review_not_found" ? http::Status::NotFound
                                                       : http::Status::InternalError;
                       return ErrorJson(status, error, "审核失败");
                   }
                   const auto item = dao().GetReviewItem(review_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"review\":" +
                                   (item ? ReviewItemJson(*item)
                                         : std::string("null")) + "}");
               });

    // ================= 9.3 举报 + 回执 =================

    route_add(http::Method::Post, "/api/reports",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::string target_type =
                       Trim(JsonField(request.body, "target_type"));
                   const std::int64_t target_id = JsonInt(request.body, "target_id", 0);
                   const std::string reason = Trim(JsonField(request.body, "reason"));
                   const std::string detail = Trim(JsonField(request.body, "detail"));
                   if (Utf8Length(detail) > 200) {
                       return ErrorJson(http::Status::BadRequest, "invalid_detail",
                                        "补充说明最多 200 字");
                   }
                   std::string error;
                   const auto report = dao().CreateReport(
                       auth->user_id, target_type, target_id, reason, detail, &error);
                   if (!report) {
                       const http::Status status =
                           error == "target_not_found" ? http::Status::NotFound
                           : error == "invalid_target_type" || error == "invalid_reason"
                               ? http::Status::BadRequest
                               : http::Status::InternalError;
                       return ErrorJson(status,
                                        error.empty() ? "report_failed" : error,
                                        "举报失败");
                   }
                   return Json(http::Status::Created,
                               "{\"ok\":true,\"report\":" + ReportJson(*report) +
                                   ",\"receipt\":\"R-" +
                                   std::to_string(report->id) +
                                   "\",\"sla_hours\":24}");
               });

    route_add(http::Method::Get, "/api/reports/:id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto report = dao().GetReport(ParamInt(params, "id"));
                   if (!report) {
                       return ErrorJson(http::Status::NotFound, "report_not_found");
                   }
                   if (report->reporter_id != auth->user_id &&
                       !IsAdmin(dao(), auth->user_id)) {
                       return ErrorJson(http::Status::Forbidden, "forbidden",
                                        "只能查看自己的举报回执");
                   }
                   return Json(http::Status::Ok,
                               "{\"report\":" + ReportJson(*report) + "}");
               });

    route_add(http::Method::Get, "/api/admin/reports",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   if (!IsAdmin(dao(), auth->user_id)) {
                       return ErrorJson(http::Status::Forbidden, "forbidden_admin",
                                        "仅管理员可访问");
                   }
                   std::string status = request.query_value("status");
                   if (status.empty()) {
                       status = "pending";
                   }
                   if (status == "all") {
                       status.clear();
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 50));
                   const auto reports = dao().ListReports(status, limit);
                   std::string body = "{\"count\":" +
                                      std::to_string(reports.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < reports.size(); ++i) {
                       if (i != 0) body += ',';
                       body += ReportJson(reports[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Post, "/api/admin/reports/:id/handle",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   if (!IsAdmin(dao(), auth->user_id)) {
                       return ErrorJson(http::Status::Forbidden, "forbidden_admin",
                                        "仅管理员可访问");
                   }
                   std::string action = Trim(JsonField(request.body, "action"));
                   if (action.empty()) {
                       action = "dismiss";
                   }
                   std::string note = Trim(JsonField(request.body, "note"));
                   if (note.empty()) {
                       note = action == "remove" ? "内容违规，已下架" : "已核实处理";
                   }
                   if (Utf8Length(note) > 200) {
                       return ErrorJson(http::Status::BadRequest, "invalid_note",
                                        "处理说明最多 200 字");
                   }
                   const std::int64_t report_id = ParamInt(params, "id");
                   std::string error;
                   if (!dao().HandleReport(report_id, auth->user_id, action, note,
                                           &error)) {
                       const http::Status status =
                           error == "report_not_found" ? http::Status::NotFound
                           : error == "already_handled" ? http::Status::Conflict
                           : error == "invalid_action" ? http::Status::BadRequest
                                                       : http::Status::InternalError;
                       return ErrorJson(status, error, "处理失败");
                   }
                   const auto report = dao().GetReport(report_id);
                   // L6：直播弹幕「下架」= 隐藏；回执显式带 hidden 字段供前端/脚本确认。
                   std::string hidden_field;
                   if (action == "remove" && report &&
                       report->target_type == "live_message") {
                       hidden_field = dao().IsLiveMessageHidden(report->target_id)
                                          ? ",\"hidden\":true"
                                          : ",\"hidden\":false";
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"report\":" +
                                   (report ? ReportJson(*report)
                                           : std::string("null")) +
                                   hidden_field + "}");
               });

    // ================= 9.4 拉黑 =================

    route_add(http::Method::Post, "/api/users/:id/block",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   bool created = false;
                   std::string error;
                   if (!dao().BlockUser(auth->user_id, ParamInt(params, "id"), &created,
                                        &error)) {
                       const http::Status status =
                           error == "user_not_found" ? http::Status::NotFound
                           : error == "cannot_block_self" ? http::Status::BadRequest
                                                          : http::Status::InternalError;
                       return ErrorJson(status, error, "拉黑失败");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"blocked\":true,\"created\":" +
                                   std::string(created ? "true" : "false") + "}");
               });

    route_add(http::Method::Delete, "/api/users/:id/block",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   bool removed = false;
                   if (!dao().UnblockUser(auth->user_id, ParamInt(params, "id"),
                                          &removed)) {
                       return ErrorJson(http::Status::InternalError, "unblock_failed",
                                        dao().LastError());
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"blocked\":false,\"removed\":" +
                                   std::string(removed ? "true" : "false") + "}");
               });

    route_add(http::Method::Get, "/api/users/me/blocks",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   return Json(http::Status::Ok,
                               ListJson(dao().ListBlockedUsers(auth->user_id)));
               });

    // ================= 9.5 青少年模式（简单版） =================

    route_add(http::Method::Get, "/api/users/me/teen-mode",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   return Json(http::Status::Ok,
                               TeenModeJson(dao().GetTeenMode(auth->user_id)));
               });

    route_add(http::Method::Put, "/api/users/me/teen-mode",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const TeenModeSettings current = dao().GetTeenMode(auth->user_id);
                   const bool enabled =
                       CJsonBool(request.body, "enabled", current.enabled);
                   std::int64_t minutes =
                       JsonInt(request.body, "daily_limit_minutes",
                               current.daily_limit_minutes);
                   if (minutes < 0 || minutes > 180) {
                       return ErrorJson(http::Status::BadRequest,
                                        "invalid_daily_limit",
                                        "每日时长限制需在 0-180 分钟");
                   }
                   std::string error;
                   if (!dao().SaveTeenMode(auth->user_id, enabled,
                                           static_cast<int>(minutes), &error)) {
                       return ErrorJson(http::Status::InternalError, "save_failed",
                                        error);
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"teen_mode\":" +
                                   TeenModeJson(dao().GetTeenMode(auth->user_id)) +
                                   "}");
               });


    // ============ 10. 功能扩展（2026-11-30）：历史/稍后再看/评论点赞/话题 ============

    route_add(http::Method::Get, "/api/history",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int limit = std::max(
                       1, static_cast<int>(std::min<std::int64_t>(
                              QueryInt(request, "limit", 50), 100)));
                   const auto items = dao().ListWatchHistory(auth->user_id, limit);
                   std::string body = "{\"count\":" + std::to_string(items.size()) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < items.size(); ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += WatchHistoryJson(items[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Post, "/api/history",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = JsonInt(request.body, "video_id", 0);
                   std::int64_t progress = JsonInt(request.body, "progress_ms", 0);
                   const std::int64_t duration = JsonInt(request.body, "duration_ms", 0);
                   if (video_id <= 0) {
                       return ErrorJson(http::Status::BadRequest, "invalid_video");
                   }
                   if (!dao().GetVideo(video_id)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   if (progress < 0) {
                       progress = 0;
                   }
                   if (duration > 0 && progress > duration) {
                       progress = duration;
                   }
                   if (!dao().UpsertWatchProgress(auth->user_id, video_id, progress,
                                                  duration)) {
                       return ErrorJson(http::Status::InternalError, "save_failed");
                   }
                   return Json(http::Status::Ok, "{\"ok\":true}");
               });

    route_add(http::Method::Delete, "/api/history",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int removed = dao().ClearWatchHistory(auth->user_id);
                   if (removed < 0) {
                       return ErrorJson(http::Status::InternalError, "clear_failed");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"removed\":" + std::to_string(removed) +
                                   "}");
               });

    route_add(http::Method::Delete, "/api/history/:video_id",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "video_id");
                   const bool removed = dao().DeleteWatchHistory(auth->user_id, video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"removed\":" +
                                   std::string(removed ? "true" : "false") + "}");
               });

    route_add(http::Method::Get, "/api/videos/:id/watch-state",
               [this](const http::Request& request, const PathParams& params) {
                   const std::int64_t video_id = ParamInt(params, "id");
                   bool watch_later = false;
                   std::int64_t progress_ms = 0;
                   std::int64_t duration_ms = 0;
                   if (const auto auth =
                           m_auth.Authenticate(Header(request, "authorization"))) {
                       watch_later = dao().IsWatchLater(auth->user_id, video_id);
                       if (const auto item =
                               dao().GetWatchProgress(auth->user_id, video_id)) {
                           progress_ms = item->progress_ms;
                           duration_ms = item->duration_ms;
                       }
                   }
                   return Json(http::Status::Ok,
                               "{\"watch_later\":" +
                                   std::string(watch_later ? "true" : "false") +
                                   ",\"progress_ms\":" + std::to_string(progress_ms) +
                                   ",\"duration_ms\":" + std::to_string(duration_ms) +
                                   "}");
               });

    route_add(http::Method::Post, "/api/videos/:id/watch-later",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   bool created = false;
                   std::string error;
                   if (!dao().AddWatchLater(auth->user_id, video_id, &created, &error)) {
                       if (error == "video_not_found") {
                           return ErrorJson(http::Status::NotFound, "video_not_found");
                       }
                       return ErrorJson(http::Status::InternalError, "save_failed", error);
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"watch_later\":true,\"created\":" +
                                   std::string(created ? "true" : "false") + "}");
               });

    route_add(http::Method::Delete, "/api/videos/:id/watch-later",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   bool removed = false;
                   std::string error;
                   if (!dao().RemoveWatchLater(auth->user_id, video_id, &removed,
                                               &error)) {
                       return ErrorJson(http::Status::InternalError, "save_failed", error);
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"watch_later\":false,\"removed\":" +
                                   std::string(removed ? "true" : "false") + "}");
               });

    route_add(http::Method::Get, "/api/watch-later",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int limit = std::max(
                       1, static_cast<int>(std::min<std::int64_t>(
                              QueryInt(request, "limit", 50), 100)));
                   return Json(http::Status::Ok,
                               VideoListJson(dao().ListWatchLater(auth->user_id, limit)));
               });

    route_add(http::Method::Post, "/api/comments/:id/like",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t comment_id = ParamInt(params, "id");
                   bool created = false;
                   std::int64_t like_count = 0;
                   std::string error;
                   if (!dao().AddCommentLike(auth->user_id, comment_id, &created,
                                             &like_count, &error)) {
                       if (error == "comment_not_found") {
                           return ErrorJson(http::Status::NotFound, "comment_not_found");
                       }
                       return ErrorJson(http::Status::InternalError, "save_failed", error);
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"liked\":true,\"like_count\":" +
                                   std::to_string(like_count) + "}");
               });

    route_add(http::Method::Delete, "/api/comments/:id/like",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t comment_id = ParamInt(params, "id");
                   bool removed = false;
                   std::int64_t like_count = 0;
                   std::string error;
                   if (!dao().RemoveCommentLike(auth->user_id, comment_id, &removed,
                                                &like_count, &error)) {
                       if (error == "comment_not_found") {
                           return ErrorJson(http::Status::NotFound, "comment_not_found");
                       }
                       return ErrorJson(http::Status::InternalError, "save_failed", error);
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"liked\":false,\"like_count\":" +
                                   std::to_string(like_count) + "}");
               });

    // 话题页：按标签名聚合已发布作品 + 视频数/播放量（需求 5.2）。
    route_add(http::Method::Get, "/api/topics/:name",
               [this](const http::Request& request, const PathParams& params) {
                   const std::string name = http::UrlDecode(params.at("name"));
                   if (name.empty()) {
                       return ErrorJson(http::Status::BadRequest, "invalid_topic");
                   }
                   std::int64_t viewer_id = 0;
                   if (const auto auth =
                           m_auth.Authenticate(Header(request, "authorization"))) {
                       viewer_id = auth->user_id;
                   }
                   std::vector<Video> hits;
                   std::int64_t plays = 0;
                   for (const Video& video : dao().ListFeed(5000, 0, viewer_id)) {
                       bool matched = false;
                       for (const std::string& tag : video.tags) {
                           if (tag == name) {
                               matched = true;
                               break;
                           }
                       }
                       if (matched) {
                           plays += video.play_count;
                           hits.push_back(video);
                       }
                   }
                   const std::size_t shown = std::min<std::size_t>(hits.size(), 30);
                   std::string body = "{\"name\":\"" + JsonEscape(name) +
                                      "\",\"video_count\":" +
                                      std::to_string(hits.size()) +
                                      ",\"play_count\":" + std::to_string(plays) +
                                      ",\"items\":[";
                   for (std::size_t i = 0; i < shown; ++i) {
                       if (i != 0) {
                           body += ',';
                       }
                       body += TopicVideoJson(hits[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    route_add(http::Method::Get, "/api/routes", [&router](const http::Request&, const PathParams&) {
        return Json(http::Status::Ok, "{\"routes\":\"" + JsonEscape(router.Describe()) + "\"}");
    });

    // ---------------- 本地实时 HLS 反代 ----------------
    // 本地 /media/live/... 是 MediaMTX 的静态落盘副本（不刷新），必须改走 8888。
    // douyin::Router 无前缀通配，HLS 只有 `.../<path>/<file>` 4~5 段，逐层注册。
    {
        const auto hls_proxy = [](const http::Request& request, const PathParams&) {
            return ProxyHls(request);
        };
        route_add(http::Method::Get, "/hls/:a/:b/:c", hls_proxy);
        route_add(http::Method::Get, "/hls/:a/:b/:c/:d", hls_proxy);
        route_add(http::Method::Head, "/hls/:a/:b/:c", hls_proxy);
        route_add(http::Method::Head, "/hls/:a/:b/:c/:d", hls_proxy);
    }
}

}  // namespace douyin
