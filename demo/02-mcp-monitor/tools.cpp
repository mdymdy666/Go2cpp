/**
 * @file tools.cpp
 * @brief 五个 MCP 工具的实现。
 *
 * ## 数据流
 * ```
 * agent --tools/call--> McpSession --Registry::InvokeTool--> ToolSet::Xxx
 *                                                              |
 *                                     +------------------------+------------------+
 *                                     |                        |                  |
 *                                 30201 HTTP               /proc/self        fork/exec
 * ```
 * 工具内部不做鉴权（session 已做）、不写历史（session 统一写），只负责
 * 「校验参数 -> 执行受限操作 -> 返回结构化结果」。
 */

#include "tools.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <sys/resource.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace demo02 {
namespace {

using go2cpp::mcp::ToolContext;
using go2cpp::mcp::ToolResult;

/// GMP debug 面的五个只读端点（顺序与文档一致）。
constexpr std::array<const char*, 5> kGmpEndpoints{
    "/debug/scheduler", "/debug/events", "/debug/sync", "/debug/resources",
    "/debug/fibers"};

/// 命令白名单前缀：只允许这些「读操作」形态的命令。
constexpr std::array<const char*, 7> kAllowedPrefixes{
    "curl ", "ls ", "cat ", "ss ", "pgrep ", "head ", "tail "};

/// 单条命令长度上限（防止把超长脚本塞进 shell）。
constexpr std::size_t kMaxCommandLength = 512;

/// file_read 的允许目录（相对仓库根）。
constexpr std::string_view kFileReadRoot = "docs/demos/";

/// file_read 单文件上限。
constexpr std::size_t kMaxFileReadBytes = 512 * 1024;

/// gmp_status 的缓存有效期。
constexpr auto kGmpCacheTtl = std::chrono::milliseconds(800);

/// 从参数对象里取字符串；缺失/类型不对返回 fallback。
std::string ArgString(const json& arguments, const char* name,
                      const std::string& fallback = {}) {
    const auto it = arguments.find(name);
    if (it == arguments.end() || !it->is_string()) {
        return fallback;
    }
    return it->get<std::string>();
}

/// 从参数对象里取整数并夹到 [min_value, max_value]。
int ArgInt(const json& arguments, const char* name, int fallback, int min_value,
           int max_value) {
    const auto it = arguments.find(name);
    if (it == arguments.end() || !it->is_number_integer()) {
        return fallback;
    }
    const long long value = it->get<long long>();
    if (value < min_value) {
        return min_value;
    }
    if (value > max_value) {
        return max_value;
    }
    return static_cast<int>(value);
}

/**
 * @brief 检查命令里是否含 shell 元字符。
 *
 * 白名单只约束「第一个词」，如果允许 `;`、`|`、`&&`、`$()`、重定向，攻击者可以
 * 在合法前缀后面拼接任意命令，白名单就形同虚设。这里直接拒绝这些字符；
 * `*`、`?`、`[]` 属于 glob，不改变执行语义，保留给 `ls`/`pgrep` 使用。
 */
bool ContainsShellMeta(std::string_view command) {
    static constexpr std::string_view kMeta = ";|&`$><\n\r#\x00";
    return command.find_first_of(kMeta) != std::string_view::npos;
}

/// 返回命中的白名单前缀；没有命中返回空串。
std::string MatchAllowedPrefix(std::string_view command) {
    for (const char* prefix : kAllowedPrefixes) {
        if (StartsWith(command, prefix)) {
            return prefix;
        }
    }
    return {};
}

/// 从 `/proc/self/status` 的 `Key: value` 行取字符串。
std::string StatusField(const std::string& status, std::string_view key) {
    const std::string prefix = std::string(key) + ":";
    for (const std::string& line : SplitLines(status)) {
        if (StartsWith(line, prefix)) {
            return Trim(std::string_view(line).substr(prefix.size()));
        }
    }
    return {};
}

/// 取 `/proc/self/status` 里 `Key:   123 kB` 的整数部分（单位 KiB）。
std::uint64_t StatusNumber(const std::string& status, std::string_view key) {
    const std::string value = StatusField(status, key);
    if (value.empty()) {
        return 0;
    }
    return static_cast<std::uint64_t>(std::strtoull(value.c_str(), nullptr, 10));
}

/// 把 `/proc/self/cmdline` 的 NUL 分隔参数拼成一行。
std::string CmdlineText(const std::string& raw) {
    std::string out;
    for (const char ch : raw) {
        out.push_back(ch == '\0' ? ' ' : ch);
    }
    return Trim(out);
}

/// 统计 `/proc/self/fd` 的条目数（打开的文件描述符）。
int CountOpenFds() {
    int count = 0;
    DIR* dir = ::opendir("/proc/self/fd");
    if (dir == nullptr) {
        return 0;
    }
    while (::readdir(dir) != nullptr) {
        ++count;
    }
    ::closedir(dir);
    // 去掉 "." 与 ".."；opendir 自己也会占一个 fd，但它在 closedir 前计数。
    return count > 2 ? count - 2 : 0;
}

/// 统计 /proc/cpuinfo 的 processor 行数（CPU 逻辑核数）。
int CountCpuInfoProcessors() {
    const std::string cpuinfo = ReadProcFile("/proc/cpuinfo");
    int count = 0;
    for (const std::string& line : SplitLines(cpuinfo)) {
        if (StartsWith(line, "processor")) {
            ++count;
        }
    }
    return count;
}

/// 读 /proc/meminfo 的某个字段（单位 kB）。
std::uint64_t MemInfoKib(std::string_view key) {
    const std::string meminfo = ReadProcFile("/proc/meminfo");
    const std::string prefix = std::string(key) + ":";
    for (const std::string& line : SplitLines(meminfo)) {
        if (StartsWith(line, prefix)) {
            return static_cast<std::uint64_t>(std::strtoull(line.c_str() + prefix.size(),
                                                            nullptr, 10));
        }
    }
    return 0;
}

/// 解析 /proc/self/stat 的 utime/stime（返回毫秒）。
void ParseSelfCpuTime(std::int64_t& user_ms, std::int64_t& sys_ms) {
    user_ms = 0;
    sys_ms = 0;
    const std::string stat = ReadProcFile("/proc/self/stat");
    if (stat.empty()) {
        return;
    }
    // comm 字段可能含空格/括号：从最后一个 ')' 之后再切分。
    const std::size_t close = stat.rfind(')');
    if (close == std::string::npos || close + 2U >= stat.size()) {
        return;
    }
    const std::string rest = stat.substr(close + 2U);
    std::istringstream stream(rest);
    std::string field;
    long ticks = 0;
    // rest 从第 3 个字段 state 开始；utime 是第 14 个字段、stime 第 15 个。
    for (int index = 3; index <= 15 && (stream >> field); ++index) {
        if (index == 14 || index == 15) {
            ticks = std::strtol(field.c_str(), nullptr, 10);
            const long hz = ::sysconf(_SC_CLK_TCK);
            const std::int64_t ms =
                hz > 0 ? static_cast<std::int64_t>(ticks) * 1000 / hz : 0;
            if (index == 14) {
                user_ms = ms;
            } else {
                sys_ms = ms;
            }
        }
    }
}

/// 读 /proc/self/limits，返回前若干行（原样文本）。
std::string ReadLimits() {
    const std::string limits = ReadProcFile("/proc/self/limits");
    const auto lines = SplitLines(limits);
    std::string out;
    for (std::size_t i = 0; i < lines.size() && i < 20U; ++i) {
        if (i != 0U) {
            out += "\n";
        }
        out += lines[i];
    }
    return out;
}

/// 检查 URL 是否指向云元数据服务（SSRF 防护）。
bool IsMetadataHost(const std::string& host) {
    const std::string lowered = ToLower(host);
    return lowered == "169.254.169.254" || lowered == "metadata.google.internal" ||
           lowered == "100.100.100.200";
}

/// 把工具结果文本限制在上限内。
std::string ClampText(std::string text, std::size_t limit) {
    if (text.size() <= limit) {
        return text;
    }
    return TruncateUtf8(text, limit) + "\n…[文本已截断]";
}

/// 注册一个工具（把 schema 与描述收拢在一处，避免五份重复代码）。
void RegisterOne(go2cpp::mcp::Registry& registry, std::string name,
                 std::string description, json schema,
                 std::function<ToolResult(const ToolContext&)> handler) {
    go2cpp::mcp::Tool tool;
    tool.name = std::move(name);
    tool.description = std::move(description);
    tool.input_schema = std::move(schema);
    tool.handler = std::move(handler);
    registry.RegisterTool(std::move(tool));
}

}  // namespace

std::string EndpointHost(const std::string& url) {
    std::string host;
    std::string path;
    std::string error;
    std::uint16_t port = 80;
    if (!ParseHttpUrl(url, host, port, path, error)) {
        return url;
    }
    return host + ":" + std::to_string(port);
}

ToolSet::ToolSet(ToolOptions options) : options_(std::move(options)) {
    if (options_.gmp_base.empty()) {
        options_.gmp_base = std::string(kGmpBase);
    }
    if (options_.max_text_bytes == 0U) {
        options_.max_text_bytes = kMaxToolTextBytes;
    }
}

std::vector<std::string> ToolSet::Names() {
    return {"gmp_status", "run_command", "system_info", "file_read", "http_get"};
}

go2cpp::mcp::ToolResult ToolSet::Error(int error_code, std::string message) {
    ToolResult result;
    result.is_error = true;
    result.content.push_back(go2cpp::mcp::Content{"text", message});
    result.structured = json{{"ok", false},
                             {"error_code", error_code},
                             {"message", message}};
    return result;
}

go2cpp::mcp::ToolResult ToolSet::Success(json payload) const {
    std::string text =
        payload.dump(2, ' ', false, json::error_handler_t::replace);
    text = ClampText(std::move(text), options_.max_text_bytes);
    ToolResult result;
    result.is_error = false;
    result.content.push_back(go2cpp::mcp::Content{"text", std::move(text)});
    result.structured = std::move(payload);
    return result;
}

// ---------------------------------------------------------------------------
// 工具 1：gmp_status
// ---------------------------------------------------------------------------

json ToolSet::GmpStatusJson(const std::string& only_endpoint, int timeout_ms,
                            bool use_cache) {
    if (use_cache && only_endpoint.empty()) {
        std::lock_guard<std::mutex> lock(gmp_mutex_);
        const auto age = Clock::now() - gmp_cached_at_;
        if (!gmp_cache_.is_null() && age < kGmpCacheTtl) {
            json cached = gmp_cache_;
            cached["cached"] = true;
            cached["cache_age_ms"] =
                std::chrono::duration_cast<std::chrono::milliseconds>(age).count();
            return cached;
        }
    }

    json out = json::object();
    out["base"] = options_.gmp_base;
    out["generated_at"] = IsoNow();
    out["available"] = false;
    out["cached"] = false;
    out["endpoints"] = json::object();
    const auto started = Clock::now();
    bool any_ok = false;
    int failed = 0;

    for (const char* endpoint : kGmpEndpoints) {
        if (!only_endpoint.empty() && only_endpoint != endpoint) {
            continue;
        }
        const std::string url = options_.gmp_base + endpoint;
        const HttpResult response = ::demo02::HttpGet(
            url, std::chrono::milliseconds(timeout_ms), 8 * 1024);
        json item = json::object();
        item["url"] = url;
        item["elapsed_ms"] = response.elapsed_ms;
        if (!response.ok) {
            ++failed;
            item["ok"] = false;
            item["error"] = response.error;
            item["hint"] =
                "30201 未启动或不可达：先在另一个终端启动 gmp_demo（只读探针），"
                "再调用本工具；demo02 不会替你启动它";
        } else {
            any_ok = true;
            item["ok"] = true;
            item["http_status"] = response.status;
            item["truncated"] = response.truncated;
            json parsed = json::parse(response.body, nullptr, false);
            if (!parsed.is_discarded()) {
                item["body"] = std::move(parsed);
            } else {
                item["body_text"] = response.body;
            }
        }
        out["endpoints"][endpoint] = std::move(item);
    }

    out["available"] = any_ok;
    out["failed"] = failed;
    // 顶层摘要：把 /debug/scheduler 的关键指标平铺，agent 不必自己从
    // endpoints["/debug/scheduler"].body.scheduler 里逐层挖；数值全部来自
    // 30201 的真实响应，不造假。
    json gmp_summary = json::object();
    gmp_summary["available"] = any_ok;
    const auto scheduler_it = out["endpoints"].find("/debug/scheduler");
    if (scheduler_it != out["endpoints"].end() && scheduler_it->is_object() &&
        scheduler_it->value("ok", false) && scheduler_it->contains("body") &&
        (*scheduler_it)["body"].is_object() &&
        (*scheduler_it)["body"].contains("scheduler") &&
        (*scheduler_it)["body"]["scheduler"].is_object()) {
        const json& scheduler = (*scheduler_it)["body"]["scheduler"];
        gmp_summary["processor_count"] = scheduler.value("processor_count", 0);
        gmp_summary["worker_count"] = scheduler.value("worker_count", 0);
        gmp_summary["runnable_total"] = scheduler.value("runnable_total", 0);
        gmp_summary["running"] = scheduler.value("running", false);
        if (scheduler.contains("runqueue") && scheduler["runqueue"].is_object()) {
            gmp_summary["runqueue"] = scheduler["runqueue"];
        }
    }
    out["summary"] = std::move(gmp_summary);
    out["elapsed_ms"] =
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - started)
            .count();
    if (!any_ok) {
        out["error"] =
            "五个 debug 端点全部失败：" + std::string(options_.gmp_base) +
            " 没有响应（30201 未启动、端口被占或 gmp_demo 已退出）";
    }

    if (use_cache && only_endpoint.empty() && any_ok) {
        std::lock_guard<std::mutex> lock(gmp_mutex_);
        gmp_cache_ = out;
        gmp_cached_at_ = Clock::now();
    }
    return out;
}

go2cpp::mcp::ToolResult ToolSet::GmpStatus(const ToolContext& context) {
    const std::string endpoint = Trim(ArgString(context.arguments, "endpoint"));
    const int timeout_ms = ArgInt(context.arguments, "timeout_ms", 1200, 100, 5000);
    if (!endpoint.empty()) {
        bool known = false;
        for (const char* candidate : kGmpEndpoints) {
            if (endpoint == candidate) {
                known = true;
                break;
            }
        }
        if (!known) {
            return Error(-32602,
                         "endpoint 必须是以下之一：/debug/scheduler、/debug/events、"
                         "/debug/sync、/debug/resources、/debug/fibers；收到的值：'" +
                             endpoint + "'");
        }
    }

    json payload = GmpStatusJson(endpoint, timeout_ms, /*use_cache=*/true);
    if (!payload.value("available", false)) {
        ToolResult result = Error(-32000, payload.value("error", "30201 不可达"));
        // 错误文本之外仍把各端点的诊断放进 structured，方便 agent 定位。
        result.structured["gmp"] = payload;
        return result;
    }
    return Success(std::move(payload));
}

// ---------------------------------------------------------------------------
// 工具 2：run_command
// ---------------------------------------------------------------------------

go2cpp::mcp::ToolResult ToolSet::RunCommand(const ToolContext& context) {
    const std::string raw = ArgString(context.arguments, "command");
    const std::string command = Trim(raw);
    if (command.empty()) {
        return Error(-32602, "command 不能为空");
    }
    if (command.size() > kMaxCommandLength) {
        return Error(-32602, "command 超长（上限 " +
                                  std::to_string(kMaxCommandLength) + " 字节）");
    }

    const std::string prefix = MatchAllowedPrefix(command);
    if (prefix.empty()) {
        return Error(
            -32602,
            "安全拒绝：命令前缀不在白名单内。允许的前缀只有 curl / ls / cat / "
            "ss / pgrep / head / tail（必须带一个空格再接参数），收到：'" +
                OneLine(command, 120) + "'");
    }
    if (ContainsShellMeta(command)) {
        return Error(-32602,
                     "安全拒绝：命令含 shell 元字符（; | & ` $ > < 换行 #）。"
                     "白名单只允许单条简单命令，不允许拼接/重定向/命令替换。");
    }

    const ProcessResult result =
        RunShell(command, std::chrono::milliseconds(10000), 32 * 1024);

    json payload = json::object();
    payload["command"] = command;
    payload["allowed_prefix"] = Trim(prefix);
    payload["exit_code"] = result.exit_code;
    payload["timed_out"] = result.timed_out;
    payload["duration_ms"] = result.duration_ms;
    payload["stdout"] = result.out;
    payload["stderr"] = result.err;
    payload["stdout_truncated"] = result.out_truncated;
    payload["stderr_truncated"] = result.err_truncated;
    payload["ok"] = result.ok && !result.timed_out && result.exit_code == 0;

    ToolResult tool_result = Success(std::move(payload));
    if (!result.ok) {
        tool_result.is_error = true;
    } else if (result.timed_out) {
        tool_result.is_error = true;
    } else if (result.exit_code != 0) {
        tool_result.is_error = true;
    }
    return tool_result;
}

// ---------------------------------------------------------------------------
// 工具 3：system_info
// ---------------------------------------------------------------------------

go2cpp::mcp::ToolResult ToolSet::SystemInfo(const ToolContext& /*context*/) {
    const std::string status = ReadProcFile("/proc/self/status");
    json payload = json::object();
    payload["ok"] = true;
    payload["collected_at"] = IsoNow();
    payload["pid"] = static_cast<long long>(::getpid());
    payload["ppid"] = static_cast<long long>(::getppid());
    payload["uid"] = static_cast<long long>(::getuid());
    payload["gid"] = static_cast<long long>(::getgid());
    payload["exe"] = ExecutablePath();
    payload["cmdline"] = CmdlineText(ReadProcFile("/proc/self/cmdline"));
    payload["threads"] = CurrentThreadCount();
    payload["rss_kib"] = CurrentRssKib();
    payload["vm_peak_kib"] = StatusNumber(status, "VmPeak");
    payload["vm_size_kib"] = StatusNumber(status, "VmSize");
    payload["context_switches"] = json{
        {"voluntary", StatusNumber(status, "voluntary_ctxt_switches")},
        {"nonvoluntary", StatusNumber(status, "nonvoluntary_ctxt_switches")}};

    std::int64_t user_ms = 0;
    std::int64_t sys_ms = 0;
    ParseSelfCpuTime(user_ms, sys_ms);
    payload["cpu_time_ms"] = json{{"user", user_ms}, {"system", sys_ms}};

    struct rusage usage {};
    if (::getrusage(RUSAGE_SELF, &usage) == 0) {
        payload["rusage"] = json{{"max_rss_kib", usage.ru_maxrss},
                                 {"user_ms", static_cast<long long>(usage.ru_utime.tv_sec) *
                                                 1000 +
                                                 usage.ru_utime.tv_usec / 1000},
                                 {"system_ms",
                                  static_cast<long long>(usage.ru_stime.tv_sec) * 1000 +
                                      usage.ru_stime.tv_usec / 1000}};
    }

    struct utsname uts {};
    if (::uname(&uts) == 0) {
        payload["uname"] = json{{"sysname", uts.sysname},
                                {"nodename", uts.nodename},
                                {"release", uts.release},
                                {"version", uts.version},
                                {"machine", uts.machine}};
    }

    payload["memory_kib"] = json{{"total", MemInfoKib("MemTotal")},
                                 {"available", MemInfoKib("MemAvailable")}};
    payload["cpu_count"] = CountCpuInfoProcessors();
    payload["open_fds"] = CountOpenFds();
    payload["limits"] = ReadLimits();
    payload["scheduler_hint"] =
        "GMP 调度器指标（P/M/G、runnable、事件环）请调用 gmp_status";
    return Success(std::move(payload));
}

// ---------------------------------------------------------------------------
// 工具 4：file_read
// ---------------------------------------------------------------------------

go2cpp::mcp::ToolResult ToolSet::FileRead(const ToolContext& context) {
    std::string relative = Trim(ArgString(context.arguments, "path"));
    if (relative.empty()) {
        return Error(-32602, "path 不能为空（形如 docs/demos/mcp-gmp.md）");
    }
    if (StartsWith(relative, "/")) {
        return Error(-32602, "只允许相对仓库根的路径，不允许绝对路径");
    }
    if (!StartsWith(relative, kFileReadRoot)) {
        relative = std::string(kFileReadRoot) + relative;
    }

    std::string error;
    const std::string resolved = ResolveRepoPath(options_.repo_root, relative, error);
    if (resolved.empty()) {
        return Error(-32602, error);
    }

    std::error_code ec;
    const auto demos_root = std::filesystem::weakly_canonical(
        std::filesystem::path(options_.repo_root) / "docs" / "demos", ec);
    if (ec) {
        return Error(-32000, "仓库 docs/demos 目录不可解析");
    }
    const std::string demos_text = demos_root.string();
    if (resolved != demos_text && !StartsWith(resolved, demos_text + "/")) {
        return Error(-32602, "安全拒绝：file_read 只允许读 docs/demos/**，收到：" +
                                 OneLine(relative, 120));
    }

    bool truncated = false;
    const std::string content =
        ReadFileLimited(resolved, kMaxFileReadBytes, error, truncated);
    if (!error.empty()) {
        return Error(-32602, error);
    }
    // 二进制文件（NUL 字节）不是「可读文本」，直接拒绝，避免把无效 UTF-8
    // 塞进 JSON 文本块（历史表/UI 都会受污染）。
    if (content.find('\0') != std::string::npos) {
        return Error(-32602,
                     "file_read 只支持文本文件：该文件含 NUL 字节（二进制），"
                     "请改用 run_command + head 或直接用专用工具");
    }

    const std::size_t lines = SplitLines(content).size();
    json payload = json::object();
    payload["ok"] = true;
    payload["path"] = relative;
    payload["resolved"] = resolved;
    payload["bytes"] = content.size();
    payload["lines"] = lines;
    payload["truncated"] = truncated;
    payload["content"] = content;
    // 文本是给人/agent 看的：先给元信息，再给正文。
    std::string text = "path: " + relative + "\nbytes: " + std::to_string(content.size()) +
                       "\nlines: " + std::to_string(lines) +
                       (truncated ? "\n[文件超过 512 KiB，已截断]" : "") +
                       "\n--- content ---\n" + content;
    text = ClampText(std::move(text), options_.max_text_bytes);
    ToolResult result;
    result.is_error = false;
    result.content.push_back(go2cpp::mcp::Content{"text", std::move(text)});
    result.structured = std::move(payload);
    return result;
}

// ---------------------------------------------------------------------------
// 工具 5：http_get
// ---------------------------------------------------------------------------

go2cpp::mcp::ToolResult ToolSet::HttpGet(const ToolContext& context) {
    const std::string url = Trim(ArgString(context.arguments, "url"));
    if (url.empty()) {
        return Error(-32602, "url 不能为空（只支持 http://）");
    }
    if (url.size() > 2048) {
        return Error(-32602, "url 超长（上限 2048 字符）");
    }
    std::string host;
    std::string path;
    std::string parse_error;
    std::uint16_t port = 80;
    if (!ParseHttpUrl(url, host, port, path, parse_error)) {
        return Error(-32602, parse_error);
    }
    if (IsMetadataHost(host)) {
        return Error(-32602, "安全拒绝：禁止访问云元数据地址（" + host + "）");
    }

    const int timeout_ms = ArgInt(context.arguments, "timeout_ms", 2000, 100, 5000);
    const int max_bytes = ArgInt(context.arguments, "max_bytes", 32768, 256, 65536);
    // 注意：成员函数名与全局函数同名，这里显式限定到命名空间，避免递归解析。
    const HttpResult response =
        ::demo02::HttpGet(url, std::chrono::milliseconds(timeout_ms),
                          static_cast<std::size_t>(max_bytes));

    json payload = json::object();
    payload["url"] = url;
    payload["elapsed_ms"] = response.elapsed_ms;
    payload["truncated"] = response.truncated;
    if (!response.ok) {
        payload["ok"] = false;
        payload["error"] = response.error;
        ToolResult result = Error(-32000, "HTTP GET 失败：" + response.error);
        result.structured["http"] = payload;
        return result;
    }
    payload["ok"] = true;
    payload["status"] = response.status;
    payload["content_type"] = response.content_type;
    payload["body"] = response.body;
    ToolResult result = Success(std::move(payload));
    if (response.status >= 400) {
        result.is_error = true;
    }
    return result;
}

// ---------------------------------------------------------------------------
// 注册
// ---------------------------------------------------------------------------

void ToolSet::RegisterAll(go2cpp::mcp::Registry& registry) {
    RegisterOne(
        registry, "gmp_status",
        "只读 GMP 监控：GET 127.0.0.1:30201 的 /debug/{scheduler,events,sync,"
        "resources,fibers}，返回真实调度器快照。30201 没启动时返回结构化错误。",
        json{{"type", "object"},
             {"properties",
              json{{"endpoint",
                    json{{"type", "string"},
                         {"description", "只取一个端点；省略则五个全取"},
                         {"enum", json::array({"/debug/scheduler", "/debug/events",
                                               "/debug/sync", "/debug/resources",
                                               "/debug/fibers"})}}},
                   {"timeout_ms",
                    json{{"type", "integer"},
                         {"description", "单端点超时毫秒，默认 1200"},
                         {"minimum", 100},
                         {"maximum", 5000}}}}},
             {"required", json::array()}},
        [this](const ToolContext& context) { return GmpStatus(context); });

    RegisterOne(
        registry, "run_command",
        "执行一条只读白名单命令（curl/ls/cat/ss/pgrep/head/tail 前缀），"
        "10 秒超时、输出 32 KiB 截断；拒绝 shell 元字符与拼接。",
        json{{"type", "object"},
             {"properties",
              json{{"command",
                    json{{"type", "string"},
                         {"description",
                          "完整命令，例如：ls demo 或 curl -s http://127.0.0.1:30201/"
                          "debug/scheduler"}}}}},
             {"required", json::array({"command"})}},
        [this](const ToolContext& context) { return RunCommand(context); });

    RegisterOne(
        registry, "system_info",
        "读取 /proc/self 与系统只读信息：pid、线程数、RSS、CPU 时间、上下文切换、"
        "uname、内存、fd 数、ulimit。",
        json{{"type", "object"}, {"properties", json::object()}, {"required", json::array()}},
        [this](const ToolContext& context) { return SystemInfo(context); });

    RegisterOne(
        registry, "file_read",
        "读取 docs/demos/** 下的文本文件（realpath + 前缀校验防穿越，512 KiB 上限）。",
        json{{"type", "object"},
             {"properties",
              json{{"path",
                    json{{"type", "string"},
                         {"description",
                          "相对路径，例如 docs/demos/mcp-gmp.md（也可省略 docs/demos/ 前缀）"}}}}},
             {"required", json::array({"path"})}},
        [this](const ToolContext& context) { return FileRead(context); });

    RegisterOne(
        registry, "http_get",
        "对任意 http:// URL 发只读 GET，返回状态码/Content-Type/正文（超时 5s、"
        "正文 64 KiB 上限）。",
        json{{"type", "object"},
             {"properties",
              json{{"url", json{{"type", "string"}, {"description", "http:// 开头的 URL"}}},
                   {"timeout_ms",
                    json{{"type", "integer"},
                         {"description", "超时毫秒，默认 2000"},
                         {"minimum", 100},
                         {"maximum", 5000}}},
                   {"max_bytes",
                    json{{"type", "integer"},
                         {"description", "正文上限，默认 32768"},
                         {"minimum", 256},
                         {"maximum", 65536}}}}},
             {"required", json::array({"url"})}},
        [this](const ToolContext& context) { return HttpGet(context); });
}

}  // namespace demo02
