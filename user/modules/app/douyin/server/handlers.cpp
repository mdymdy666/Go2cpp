#include "server/handlers.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "media/media_pipeline.h"
#include "server/multipart.h"
#include "server/security.h"

namespace douyin {

namespace {

namespace fs = std::filesystem;

http::Response Json(http::Status status, std::string body) {
    http::Response response;
    response.status = status;
    response.content_type = "application/json; charset=utf-8";
    response.body = std::move(body);
    return response;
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
    return ErrorJson(http::Status::Unauthorized, "unauthorized",
                     "请先登录（Authorization: Bearer <token>）");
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

std::string VideoJson(const Video& video, bool favorited) {
    std::string json = ToJson(video);
    if (!json.empty() && json.back() == '}') {
        json.pop_back();
    }
    json += ",\"status\":\"" + JsonEscape(video.status) +
            "\",\"favorited\":" + (favorited ? "true" : "false") + "}";
    return json;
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

}  // namespace

void Api::Register(Router& router) {
    // ---------------- 基础/只读 ----------------

    router.Add(http::Method::Get, "/healthz", [](const http::Request&, const PathParams&) {
        return Json(http::Status::Ok, "{\"status\":\"ok\"}");
    });

    router.Add(http::Method::Get, "/readyz", [this](const http::Request&, const PathParams&) {
        const Counts counts = m_dao.Stats();
        const bool ready = counts.users > 0 && counts.videos > 0;
        return Json(ready ? http::Status::Ok : http::Status::ServiceUnavailable,
                    std::string("{\"ready\":") + (ready ? "true" : "false") +
                        ",\"users\":" + std::to_string(counts.users) +
                        ",\"videos\":" + std::to_string(counts.videos) + "}");
    });

    router.Add(http::Method::Get, "/api/stats", [this](const http::Request&, const PathParams&) {
        const Counts c = m_dao.Stats();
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

    router.Add(http::Method::Get, "/api/users", [this](const http::Request& request, const PathParams&) {
        const int limit = static_cast<int>(QueryInt(request, "limit", 30));
        const int offset = static_cast<int>(QueryInt(request, "offset", 0));
        return Json(http::Status::Ok, ListJson(m_dao.ListUsers(limit, offset)));
    });

    router.Add(http::Method::Get, "/api/users/:id", [this](const http::Request&, const PathParams& params) {
        const auto user = m_dao.GetUser(ParamInt(params, "id"));
        if (!user) {
            return ErrorJson(http::Status::NotFound, "user_not_found");
        }
        return Json(http::Status::Ok, ToJson(*user));
    });

    router.Add(http::Method::Get, "/api/tags", [this](const http::Request& request, const PathParams&) {
        return Json(http::Status::Ok,
                    ListJson(m_dao.ListTags(static_cast<int>(QueryInt(request, "limit", 50)))));
    });

    router.Add(http::Method::Get, "/api/videos", [this](const http::Request& request, const PathParams&) {
        const int limit = static_cast<int>(QueryInt(request, "limit", 20));
        const auto before = QueryInt(request, "before_id", 0);
        return Json(http::Status::Ok, VideoListJson(m_dao.ListVideos(limit, before)));
    });

    router.Add(http::Method::Get, "/api/feed", [this](const http::Request& request, const PathParams&) {
        const int limit = static_cast<int>(QueryInt(request, "limit", 20));
        const auto before = QueryInt(request, "before_id", 0);
        return Json(http::Status::Ok, VideoListJson(m_dao.ListFeed(limit, before)));
    });

    router.Add(http::Method::Get, "/api/videos/:id", [this](const http::Request& request, const PathParams& params) {
        const auto video = m_dao.GetVideo(ParamInt(params, "id"));
        if (!video) {
            return ErrorJson(http::Status::NotFound, "video_not_found");
        }
        bool favorited = false;
        if (auto auth = m_auth.Authenticate(Header(request, "authorization"))) {
            favorited = m_dao.IsFavorited(auth->user_id, video->id);
        }
        return Json(http::Status::Ok, VideoJson(*video, favorited));
    });

    router.Add(http::Method::Get, "/api/videos/:id/comments",
               [this](const http::Request& request, const PathParams& params) {
                   const int limit = static_cast<int>(QueryInt(request, "limit", 50));
                   return Json(http::Status::Ok,
                               ListJson(m_dao.ListComments(ParamInt(params, "id"), limit)));
               });

    router.Add(http::Method::Get, "/api/users/:id/stats", [this](const http::Request&, const PathParams& params) {
        const auto user_id = ParamInt(params, "id");
        if (!m_dao.GetUser(user_id)) {
            return ErrorJson(http::Status::NotFound, "user_not_found");
        }
        const UserStats stats = m_dao.GetUserStats(user_id);
        return Json(http::Status::Ok,
                    "{\"user_id\":" + std::to_string(user_id) +
                        ",\"videos\":" + std::to_string(stats.videos) +
                        ",\"likes\":" + std::to_string(stats.likes) +
                        ",\"followers\":" + std::to_string(stats.followers) +
                        ",\"following\":" + std::to_string(stats.following) + "}");
    });

    // ---------------- 鉴权（S9） ----------------

    router.Add(http::Method::Post, "/api/auth/register",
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
                   if (m_dao.GetAccount(account, &existing, &hash)) {
                       return ErrorJson(http::Status::Conflict, "account_taken",
                                        "该手机号/邮箱已注册");
                   }
                   if (m_dao.NicknameExists(nickname, 0)) {
                       return ErrorJson(http::Status::Conflict, "nickname_taken",
                                        "昵称已被占用");
                   }
                   std::string error;
                   const std::int64_t user_id = m_dao.CreateUser(
                       account, nickname, MakePasswordHash(password), &error);
                   if (user_id <= 0) {
                       return ErrorJson(http::Status::Conflict, "register_failed", error);
                   }
                   const auto user = m_dao.GetUser(user_id);
                   return Json(http::Status::Created,
                               "{\"token\":\"" + m_auth.IssueToken(user_id) +
                                   "\",\"expires_in\":" +
                                   std::to_string(24 * 60 * 60) + ",\"user\":" +
                                   (user ? ToJson(*user) : std::string("null")) + "}");
               });

    router.Add(http::Method::Post, "/api/auth/login",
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
                   if (!m_dao.GetAccount(account, &user, &hash)) {
                       return ErrorJson(http::Status::Unauthorized,
                                        "invalid_credentials", "账号或密码错误");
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
                   return Json(http::Status::Ok,
                               "{\"token\":\"" + m_auth.IssueToken(user.id) +
                                   "\",\"expires_in\":" +
                                   std::to_string(24 * 60 * 60) + ",\"user\":" +
                                   ToJson(user) + "}");
               });

    router.Add(http::Method::Post, "/api/auth/logout",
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

    router.Add(http::Method::Get, "/api/auth/me",
               [this](const http::Request& request, const PathParams&) {
                   const auto view = m_auth.Authenticate(Header(request, "authorization"));
                   if (!view) {
                       return Unauthorized();
                   }
                   const auto user = m_dao.GetUser(view->user_id);
                   if (!user) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   return Json(http::Status::Ok, ToJson(*user));
               });

    // ---------------- 上传 / 草稿 / 发布（S4.2 + S6.2） ----------------

    router.Add(http::Method::Post, "/api/videos",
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
                   if (auto existing = m_dao.FindIdempotentVideo(
                           "video_upload", idempotency, auth->user_id)) {
                       if (auto video = m_dao.GetVideo(*existing)) {
                           return Json(http::Status::Ok,
                                       "{\"idempotent\":true,\"video\":" +
                                           VideoJson(*video, false) + "}");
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
                   MediaPipeline media;
                   std::string transcode_error;
                   const bool transcoded =
                       media.Transcode(input_abs, transcoded_abs, cover_abs,
                                       &transcode_error);
                   MediaProbe probe;
                   std::string probe_error;
                   std::string video_rel;
                   std::string cover_final;
                   std::string transcode_status;
                   if (transcoded) {
                       video_rel = transcoded_rel;
                       cover_final = cover_rel;
                       transcode_status = "done";
                       media.Probe(transcoded_abs, &probe, &probe_error);
                   } else {
                       video_rel = input_rel;
                       const auto cover_it = form.files.find("cover");
                       if (cover_it != form.files.end()) {
                           cover_final = cover_it->second.saved_path;
                       }
                       transcode_status = "pending";
                       media.Probe(input_abs, &probe, &probe_error);
                   }
                   NewVideo input;
                   input.author_id = auth->user_id;
                   input.title = title;
                   input.description = description;
                   input.video_path = "media/" + video_rel;
                   input.cover_path = cover_final.empty() ? "" : "media/" + cover_final;
                   input.duration_ms = static_cast<std::int64_t>(
                       probe.duration_seconds > 0 ? probe.duration_seconds * 1000 : 5000);
                   input.width = probe.width > 0 ? probe.width : 640;
                   input.height = probe.height > 0 ? probe.height : 360;
                   input.audio_codec = probe.has_audio ? probe.audio_codec : "aac";
                   input.has_audio = probe.has_audio;
                   input.status = "draft";
                   input.transcode_status = transcode_status;
                   input.original_path = "media/" + input_rel;
                   input.tags = tags;
                   std::string create_error;
                   const auto created = m_dao.CreateVideo(input, &create_error);
                   if (!created) {
                       return ErrorJson(http::Status::InternalError, "create_failed",
                                        create_error);
                   }
                   m_dao.SaveIdempotent("video_upload", idempotency, auth->user_id,
                                        created->id);
                   return Json(http::Status::Created,
                               "{\"idempotent\":false,\"transcoded\":" +
                                   std::string(transcoded ? "true" : "false") +
                                   ",\"transcode_error\":\"" +
                                   JsonEscape(transcode_error) + "\",\"video\":" +
                                   VideoJson(*created, false) + "}");
               });

    router.Add(http::Method::Post, "/api/videos/draft",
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
                   const auto created = m_dao.CreateVideo(input, &error);
                   if (!created) {
                       return ErrorJson(http::Status::InternalError, "create_failed", error);
                   }
                   return Json(http::Status::Created,
                               "{\"video\":" + VideoJson(*created, false) + "}");
               });

    router.Add(http::Method::Post, "/api/videos/:id/publish",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   std::string error;
                   const auto video = m_dao.PublishVideo(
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
                               "{\"ok\":true,\"video\":" + VideoJson(*video, false) + "}");
               });

    // ---------------- 评论（S4.1 + 敏感词） ----------------

    router.Add(http::Method::Post, "/api/videos/:id/comments",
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
                   if (!m_dao.VideoExists(video_id)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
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
                   if (auto recent = m_dao.FindRecentComment(video_id, auth->user_id,
                                                             content, 60)) {
                       return Json(http::Status::Ok,
                                   "{\"deduplicated\":true,\"comment\":" +
                                       ToJson(*recent) + "}");
                   }
                   std::string error;
                   const auto comment = m_dao.AddComment(video_id, auth->user_id,
                                                         parent_id, content, &error);
                   if (!comment) {
                       const http::Status status =
                           error == "video_not_found" ? http::Status::NotFound
                                                      : http::Status::BadRequest;
                       return ErrorJson(status,
                                        error.empty() ? "comment_failed" : error, "");
                   }
                   const auto video = m_dao.GetVideo(video_id);
                   return Json(http::Status::Created,
                               "{\"deduplicated\":false,\"comment\":" +
                                   ToJson(*comment) + ",\"comment_count\":" +
                                   (video ? std::to_string(video->comment_count)
                                          : std::string("null")) +
                                   "}");
               });

    // ---------------- 收藏（S4.1 幂等） ----------------

    router.Add(http::Method::Post, "/api/videos/:id/favorite",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   bool created = false;
                   std::string error;
                   if (!m_dao.AddFavorite(auth->user_id, video_id, &created, &error)) {
                       return ErrorJson(http::Status::NotFound, "favorite_failed",
                                        error.empty() ? "视频不存在" : error);
                   }
                   const auto video = m_dao.GetVideo(video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"created\":" +
                                   std::string(created ? "true" : "false") +
                                   ",\"favorited\":true,\"favorite_count\":" +
                                   (video ? std::to_string(video->favorite_count)
                                          : std::string("null")) +
                                   "}");
               });

    router.Add(http::Method::Delete, "/api/videos/:id/favorite",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t video_id = ParamInt(params, "id");
                   bool removed = false;
                   std::string error;
                   if (!m_dao.RemoveFavorite(auth->user_id, video_id, &removed, &error)) {
                       return ErrorJson(http::Status::InternalError, "unfavorite_failed", error);
                   }
                   const auto video = m_dao.GetVideo(video_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"removed\":" +
                                   std::string(removed ? "true" : "false") +
                                   ",\"favorited\":false,\"favorite_count\":" +
                                   (video ? std::to_string(video->favorite_count)
                                          : std::string("null")) +
                                   "}");
               });

    router.Add(http::Method::Get, "/api/users/me/favorites",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 20));
                   const auto before = QueryInt(request, "before_id", 0);
                   return Json(http::Status::Ok,
                               VideoListJson(m_dao.ListFavorites(auth->user_id, limit,
                                                                 before)));
               });

    // ---------------- 通知已读 ----------------

    router.Add(http::Method::Get, "/api/notifications",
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
                       m_dao.ListNotifications(user_id, limit, before);
                   std::string body =
                       "{\"count\":" + std::to_string(page.items.size()) +
                       ",\"unread\":" + std::to_string(page.unread) + ",\"items\":[";
                   for (std::size_t i = 0; i < page.items.size(); ++i) {
                       if (i != 0) body += ',';
                       body += ToJson(page.items[i]);
                   }
                   body += "]}";
                   return Json(http::Status::Ok, body);
               });

    router.Add(http::Method::Post, "/api/notifications/read-all",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const int updated = m_dao.MarkAllNotificationsRead(auth->user_id);
                   if (updated < 0) {
                       return ErrorJson(http::Status::InternalError, "mark_read_failed",
                                        m_dao.LastError());
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"updated\":" + std::to_string(updated) +
                                   ",\"unread\":0}");
               });

    router.Add(http::Method::Post, "/api/notifications/:id/read",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const std::int64_t notification_id = ParamInt(params, "id");
                   if (!m_dao.MarkNotificationRead(notification_id, auth->user_id)) {
                       return ErrorJson(http::Status::NotFound, "notification_not_found",
                                        "通知不存在或不属于当前用户");
                   }
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"id\":" + std::to_string(notification_id) +
                                   ",\"unread\":" +
                                   std::to_string(m_dao.UnreadNotifications(auth->user_id)) +
                                   "}");
               });

    // ---------------- 资料编辑（S9.2 只能改自己） ----------------

    router.Add(http::Method::Patch, "/api/users/me",
               [this](const http::Request& request, const PathParams&) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto current = m_dao.GetUser(auth->user_id);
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
                       if (m_dao.NicknameExists(nickname, auth->user_id)) {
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
                   if (!m_dao.UpdateProfile(auth->user_id, nickname, avatar, bio, &error)) {
                       return ErrorJson(http::Status::InternalError, "update_failed", error);
                   }
                   const auto updated = m_dao.GetUser(auth->user_id);
                   return Json(http::Status::Ok,
                               "{\"ok\":true,\"user\":" +
                                   (updated ? ToJson(*updated) : std::string("null")) + "}");
               });

    // ---------------- 点赞/关注（改为必须登录） ----------------

    router.Add(http::Method::Post, "/api/videos/:id/like",
               [this](const http::Request& request, const PathParams& params) {
                   const auto auth = m_auth.Authenticate(Header(request, "authorization"));
                   if (!auth) {
                       return Unauthorized();
                   }
                   const auto video_id = ParamInt(params, "id");
                   if (!m_dao.VideoExists(video_id)) {
                       return ErrorJson(http::Status::NotFound, "video_not_found");
                   }
                   if (!m_dao.AddLike(auth->user_id, video_id)) {
                       return ErrorJson(http::Status::InternalError, "like_failed",
                                        m_dao.LastError());
                   }
                   const auto video = m_dao.GetVideo(video_id);
                   return Json(http::Status::Ok,
                               std::string("{\"ok\":true,\"like_count\":") +
                                   (video ? std::to_string(video->like_count) : "null") + "}");
               });

    router.Add(http::Method::Post, "/api/users/:id/follow",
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
                   if (!m_dao.GetUser(followee)) {
                       return ErrorJson(http::Status::NotFound, "user_not_found");
                   }
                   if (!m_dao.AddFollow(follower, followee)) {
                       return ErrorJson(http::Status::InternalError, "follow_failed",
                                        m_dao.LastError());
                   }
                   return Json(http::Status::Ok, "{\"ok\":true}");
               });

    router.Add(http::Method::Get, "/api/routes", [&router](const http::Request&, const PathParams&) {
        return Json(http::Status::Ok, "{\"routes\":\"" + JsonEscape(router.Describe()) + "\"}");
    });
}

}  // namespace douyin
