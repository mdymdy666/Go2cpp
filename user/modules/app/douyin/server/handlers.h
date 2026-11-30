// Go2Cpp 抖音骨架 —— HTTP API handler（只读 + 幂等写）。
#pragma once

#include <string>

#include "server/router.h"
#include "store/dao.h"

namespace douyin {

class Api final {
public:
    Api(Dao& dao, std::string data_dir)
        : m_dao(dao), m_data_dir(std::move(data_dir)) {}

    /// @brief 注册本轮骨架的全部路由。
    void Register(Router& router);

    const std::string& data_dir() const { return m_data_dir; }

private:
    Dao& m_dao;
    std::string m_data_dir;
};

}  // namespace douyin
