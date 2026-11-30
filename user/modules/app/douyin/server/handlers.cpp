#include "server/handlers.h"

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace douyin {

namespace {

http::Response Json(http::Status status, std::string body);

std::string Escape(std::string_view text) { return JsonEscape(text); }

std::int64_t QueryInt(const http::Request& request, std::string_view key,
                      std::int64_t fallback) {
    const std::string text = request.query_value(key);
    if (text.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long long value = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != '\0' || value <= 0) {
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

template <typename T>
std::string ListJson(const std::vector<T>& items) {
    std::string body = "{\"count\":" + std::to_string(items.size()) + ",\"items\":[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            body += ',';
        }
        body += ToJson(items[i]);
    }
    body += "]}";
    return body;
}

http::Response Json(http::Status status, std::string body) {
    http::Response response;
    response.status = status;
    response.content_type = "application/json; charset=utf-8";
    response.body = std::move(body);
    return response;
}

std::string NotificationsJson(const std::vector<Notification>& items,
                              std::int64_t unread) {
    std::string body = "{\"count\":" + std::to_string(items.size()) +
                       ",\"unread\":" + std::to_string(unread) + ",\"items\":[";
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (i != 0) {
            body += ',';
        }
        body += ToJson(items[i]);
    }
    body += "]}";
    return body;
}

}  // namespace

void Api::Register(Router& router) {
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

    router.Add(http::Method::Get, "/api/users",
               [this](const http::Request& request, const PathParams&) {
                   const int limit = static_cast<int>(QueryInt(request, "limit", 30));
                   const int offset = static_cast<int>(QueryInt(request, "offset", 0));
                   return Json(http::Status::Ok,
                               ListJson(m_dao.ListUsers(limit, offset)));
               });

    router.Add(http::Method::Get, "/api/users/:id",
               [this](const http::Request&, const PathParams& params) {
                   const auto user = m_dao.GetUser(ParamInt(params, "id"));
                   if (!user) {
                       return Json(http::Status::NotFound, "{\"error\":\"user_not_found\"}");
                   }
                   return Json(http::Status::Ok, ToJson(*user));
               });

    router.Add(http::Method::Get, "/api/tags",
               [this](const http::Request& request, const PathParams&) {
                   return Json(http::Status::Ok,
                               ListJson(m_dao.ListTags(
                                   static_cast<int>(QueryInt(request, "limit", 50)))));
               });

    router.Add(http::Method::Get, "/api/videos",
               [this](const http::Request& request, const PathParams&) {
                   const int limit = static_cast<int>(QueryInt(request, "limit", 20));
                   const auto before = QueryInt(request, "before_id", 0);
                   return Json(http::Status::Ok, ListJson(m_dao.ListVideos(limit, before)));
               });

    router.Add(http::Method::Get, "/api/feed",
               [this](const http::Request& request, const PathParams&) {
                   const int limit = static_cast<int>(QueryInt(request, "limit", 20));
                   const auto before = QueryInt(request, "before_id", 0);
                   return Json(http::Status::Ok, ListJson(m_dao.ListFeed(limit, before)));
               });

    router.Add(http::Method::Get, "/api/videos/:id",
               [this](const http::Request&, const PathParams& params) {
                   const auto video = m_dao.GetVideo(ParamInt(params, "id"));
                   if (!video) {
                       return Json(http::Status::NotFound, "{\"error\":\"video_not_found\"}");
                   }
                   return Json(http::Status::Ok, ToJson(*video));
               });

    router.Add(http::Method::Get, "/api/videos/:id/comments",
               [this](const http::Request& request, const PathParams& params) {
                   const int limit = static_cast<int>(QueryInt(request, "limit", 50));
                   return Json(http::Status::Ok,
                               ListJson(m_dao.ListComments(ParamInt(params, "id"), limit)));
               });

    router.Add(http::Method::Post, "/api/videos/:id/like",
               [this](const http::Request& request, const PathParams& params) {
                   const auto user_id = QueryInt(request, "user_id", 0);
                   const auto video_id = ParamInt(params, "id");
                   if (user_id == 0 || video_id == 0) {
                       return Json(http::Status::BadRequest,
                                   "{\"error\":\"user_id_required\"}");
                   }
                   if (!m_dao.AddLike(user_id, video_id)) {
                       return Json(http::Status::InternalError,
                                   "{\"error\":\"like_failed\",\"detail\":\"" +
                                       Escape(m_dao.LastError()) + "\"}");
                   }
                   const auto video = m_dao.GetVideo(video_id);
                   return Json(http::Status::Ok,
                               std::string("{\"ok\":true,\"like_count\":") +
                                   (video ? std::to_string(video->like_count) : "null") + "}");
               });

    router.Add(http::Method::Post, "/api/users/:id/follow",
               [this](const http::Request& request, const PathParams& params) {
                   const auto follower = ParamInt(params, "id");
                   const auto followee = QueryInt(request, "followee_id", 0);
                   if (follower == 0 || followee == 0 || follower == followee) {
                       return Json(http::Status::BadRequest,
                                   "{\"error\":\"invalid_follow_pair\"}");
                   }
                   if (!m_dao.AddFollow(follower, followee)) {
                       return Json(http::Status::InternalError,
                                   "{\"error\":\"follow_failed\",\"detail\":\"" +
                                       Escape(m_dao.LastError()) + "\"}");
                   }
                   return Json(http::Status::Ok, "{\"ok\":true}");
               });

    router.Add(http::Method::Get, "/api/users/:id/stats",
               [this](const http::Request&, const PathParams& params) {
                   const auto user_id = ParamInt(params, "id");
                   if (!m_dao.GetUser(user_id)) {
                       return Json(http::Status::NotFound,
                                   "{\"error\":\"user_not_found\"}");
                   }
                   const UserStats stats = m_dao.GetUserStats(user_id);
                   return Json(http::Status::Ok,
                               "{\"user_id\":" + std::to_string(user_id) +
                                   ",\"videos\":" + std::to_string(stats.videos) +
                                   ",\"likes\":" + std::to_string(stats.likes) +
                                   ",\"followers\":" + std::to_string(stats.followers) +
                                   ",\"following\":" + std::to_string(stats.following) + "}");
               });

    router.Add(http::Method::Get, "/api/notifications",
               [this](const http::Request& request, const PathParams&) {
                   const auto user_id = QueryInt(request, "user_id", 0);
                   if (user_id == 0) {
                       return Json(http::Status::BadRequest,
                                   "{\"error\":\"user_id_required\"}");
                   }
                   const int limit = static_cast<int>(QueryInt(request, "limit", 30));
                   const auto before = QueryInt(request, "before_id", 0);
                   const NotificationPage page =
                       m_dao.ListNotifications(user_id, limit, before);
                   return Json(http::Status::Ok,
                               NotificationsJson(page.items, page.unread));
               });

    router.Add(http::Method::Get, "/api/routes",
               [&router](const http::Request&, const PathParams&) {
                   return Json(http::Status::Ok,
                               "{\"routes\":\"" + Escape(router.Describe()) + "\"}");
               });
}

}  // namespace douyin
