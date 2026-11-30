// Go2Cpp 抖音 —— HTTP API handler。
//
// 本轮新增鉴权中间件（Bearer token）、multipart 上传、评论/收藏/通知已读/
// 资料编辑。所有写接口都要求登录（401），读接口保持匿名可访问（feed/详情）。
//
// 并发（P1）：读请求由 DatabasePool 提供一个线程独占连接（`dao()` 取当前
// 绑定），写请求仍走主连接（`m_dao` + GlobalDbMutex，见 bento_adapter.cpp）。
#pragma once

#include <string>
#include <utility>

#include "media/transcode_queue.h"
#include "server/auth.h"
#include "server/router.h"
#include "store/dao.h"
#include "store/database_pool.h"

namespace douyin {

class Api final {
public:
    Api(Dao& dao, AuthService& auth, std::string data_dir,
        TranscodeQueue* transcode_queue = nullptr, DatabasePool* pool = nullptr)
        : m_dao(dao), m_auth(auth), m_data_dir(std::move(data_dir)),
          m_queue(transcode_queue), m_pool(pool) {}

    /// @brief 注册全部路由。
    void Register(Router& router);

    const std::string& data_dir() const { return m_data_dir; }

    /// @brief 当前请求应使用的 DAO：读请求绑定池连接，写请求/未绑定时用主连接。
    Dao& dao() {
        if (m_pool != nullptr) {
            if (Dao* bound = DatabasePool::Current()) {
                return *bound;
            }
        }
        return m_dao;
    }

private:
    /// @brief BUG-7：视频文件真实存在且非空（过滤转码失败/文件丢失的坏视频）。
    bool IsPlayableVideo(const Video& video) const;
    /// @brief 原地剔除不可播放的视频，避免坏内容进入 Feed/搜索。
    void DropUnplayableVideos(std::vector<Video>* videos) const;

    Dao& m_dao;
    AuthService& m_auth;
    std::string m_data_dir;
    TranscodeQueue* m_queue = nullptr;
    DatabasePool* m_pool = nullptr;
};

}  // namespace douyin
