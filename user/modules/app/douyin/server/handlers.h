// Go2Cpp 抖音 —— HTTP API handler。
//
// 本轮新增鉴权中间件（Bearer token）、multipart 上传、评论/收藏/通知已读/
// 资料编辑。所有写接口都要求登录（401），读接口保持匿名可访问（feed/详情）。
#pragma once

#include <string>
#include <utility>

#include "media/transcode_queue.h"
#include "server/auth.h"
#include "server/router.h"
#include "store/dao.h"

namespace douyin {

class Api final {
public:
    Api(Dao& dao, AuthService& auth, std::string data_dir,
        TranscodeQueue* transcode_queue = nullptr)
        : m_dao(dao), m_auth(auth), m_data_dir(std::move(data_dir)),
          m_queue(transcode_queue) {}

    /// @brief 注册全部路由。
    void Register(Router& router);

    const std::string& data_dir() const { return m_data_dir; }

private:
    Dao& m_dao;
    AuthService& m_auth;
    std::string m_data_dir;
    TranscodeQueue* m_queue = nullptr;
};

}  // namespace douyin
