/**
 * @file storage_bench.hpp
 * @brief 存储侧基准：SQLite（事务 vs 逐条 / 分页 / WAL）与自研 KV 引擎。
 *
 * 所有函数都是**阻塞**的，由 handlers.cpp 的后台线程调用。SQLite 与 KV
 * 的数据库文件固定在 `demo/06-network-storage/data/`（相对仓库根），
 * 因此从仓库根启动即可复现；README 的「运行」一节会写明。
 */

#pragma once

#include "common.hpp"

#include <cstddef>

namespace demo06 {

/**
 * @brief SQLite：1 万条批量插入（单事务 vs 逐条自动提交）并统计 WAL。
 *
 * 真实调用 `storage::DB`（`Begin/Commit/Exec/Query`）与系统 libsqlite3：
 * - 先 `DELETE FROM events` 清表；
 * - 单事务写入 `rows` 条，计时；
 * - 再逐条自动提交写入 `rows` 条，计时；
 * - 读取 `PRAGMA page_count/page_size/freelist_count/journal_mode` 与
 *   `-wal` 文件大小。
 *
 * @param rows 每种写法的条数（100..50000）。
 */
void RunSqliteBench(std::size_t rows);

/**
 * @brief 分页查询：`ORDER BY id LIMIT ? OFFSET ?`，并返回总数。
 *
 * 结果写回 `AppState::sqlite.page*`；未跑过基准时若表为空，返回 0 行而不是
 * 伪造数据。
 *
 * @param offset 偏移（0 起）。
 * @param limit  每页行数（1..100）。
 */
void RunSqlitePage(std::size_t offset, std::size_t limit);

/**
 * @brief 自研 KV：写入 / 读取 / 遍历 / Flush，并读取引擎 Stats。
 *
 * 每轮会清理 `data/demo06-kv` 后再打开（路径以 `demo06-kv` 结尾，删除前有
 * 断言），写入 `keys` 条（每 500 条一个 WriteBatch），随机读 2000 条，
 * 全量遍历一次，`Flush()` 触发 MemTable→SSTable 后再遍历一次。
 *
 * @param keys 写入键数（100..200000）。
 */
void RunKvBench(std::size_t keys);

}  // namespace demo06
