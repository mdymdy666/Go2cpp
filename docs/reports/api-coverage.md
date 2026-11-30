# Go2cpp 公开 API 与测试覆盖对照表

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

> 历史报告：文中 `Channel` 为旧名（现 `ContextChannel`），`FastChannel` 现名 `Channel`。

- **代码树**：`/UserData/CodexWorkSpace/Go2cpp`（真树；不是 `E:\CodexWorkspace\Go2Cpp` 旧副本）
- **HEAD**：`a70dd8b`；扫描时工作区另有 96 个未提交头文件修改（`git diff --stat`：96 files, +352 行），本报告基于**扫描时刻的工作区快照**，不是纯 HEAD 内容。
- **生成日期**：2026-11-13
- **扫描范围**：`include/go2cpp/**/*.hpp`（排除 `detail/`、`internal/`）+ `tests/**`
- **统计快照**：`api_cov.json`（一次性中间文件，任务结束后清理），md5 `61f6920e11001be0562abdcbc255c694`（连续两次扫描字节级一致）
- **性质**：只读静态统计。**覆盖率为下限估计**，不是精确质量门禁（见 §1.3）。

## 0. 结论摘要

| 指标 | 数值 |
|---|---:|
| 公开头文件 | 413 |
| 测试源码/脚本文件 | 644 |
| **公开 API 总数** | **8434** |
| 其中 type / method / function | 1418 / 5402 / 1614 |
| 被至少一个测试文件直接引用 | 6217 |
| **总覆盖率** | **73.71%** |
| 完全无直接引用 | 2217 |
| 覆盖率 < 50% 的模块 | 1 个：tunnel 47.55% |

覆盖率最低的 5 个模块：**tunnel 47.55%**、**config 58.13%**、**reflect 58.46%**、**logging 60.36%**、**network 62.14%**。

## 1. 口径说明

### 1.1 什么是“公开 API”

遍历 `include/go2cpp/**/*.hpp`，跳过路径中含 `detail/` 或 `internal/` 的头文件；同时跳过位于 `namespace detail` / `namespace internal` 内的符号。计入三类：

- **type**：命名空间级 `class` / `struct` / `enum class`（前向声明不算）；
- **method**：类内 `public:` 区段的成员函数（`struct` 默认 public、`class` 默认 private），跳过构造函数、析构函数、`= delete` / `= default`；`operator==` / `operator bool` 等运算符保留；
- **function**：命名空间级自由函数与函数模板。

不统计：宏、全局变量、`using` / `typedef` 别名、类内嵌套类型、隐式生成的成员、模板特化产生的重复定义。嵌套类型未单列会漏掉一部分公开类型（见 §6），因此 API 总数本身也是偏保守的。

### 1.2 什么是“被测试引用”

测试范围是 `tests/**` 下的 644 个源码/脚本文件（`.cpp/.hpp/.h/.cc/.c/.cxx/.py/.sh/.proto/.js/.ts` 等），排除二进制、`.md`/`.txt` 文档以及 `tests/go_api/scripts/*.go` oracle 生成脚本（Go 标识符与 C++ API 同名会误命中）。

判定规则（至少一条命中即算“被引用”）：

- **type**：名字出现在类型上下文——`Name::`、`Name(`、`Name<`、`Name*`、`Name&`、`Name{`、`sizeof(Name)`、`new Name`、`Name value;` 等；或测试文件名（按 `_` 分词）包含该名字；
- **method**：`Class::Name(`、`.Name(` / `->Name(` 且同文件出现 `Class`、或 `Name(` 且同文件 `Class` 出现在类型上下文；
- **function**：`Name(`。

**覆盖率 = 被至少一个测试文件直接引用名字的 API 数 / 公开 API 总数。**

### 1.3 这是下限估计（必须理解的局限）

1. **间接覆盖漏统计**：通过 `typedef` / `using` 别名、模板实例化、宏、字符串/反射注册、或只测行为而完全不写符号名的测试，不会计入。真实覆盖率通常高于本表。
2. **测试内实现/重写漏统计**：测试里写 `ControlDecision Decide(...) override` 这类实现，不算一次 `Class::Decide(` 调用，会被记为未引用。
3. **类型推导漏统计**：对象用 `auto x = make_xxx()` 创建、后续只调方法时，类型名可能一次都不出现。
4. **反向误差（可能高估）**：短名/常见名（`Size`、`Get`、`Run`、`Result`、`Error`）可能与同名符号误命中；类型口径已用“类型上下文”过滤，方法口径要求类名同文件出现，已尽量压低该误差，但无法归零。
5. 因此：**模块百分比适合横向排序、找空白区，不宜当作精确验收门禁**；按任务口径，本表整体方向视为下限。

## 2. 模块覆盖率表

按覆盖率升序排列；`core` / `scheduler` 只有转发头（132–144 字节），没有公开符号，单列在表末。

| # | 模块 | 头文件 | type | method | function | 公开 API | 被测试引用 | 覆盖率 | 未引用 |
|---:|---|---:|---:|---:|---:|---:|---:|---:|---:|
| 1 | `tunnel` | 5 | 24 | 87 | 32 | 143 | 68 | 47.55% | 75 |
| 2 | `config` | 6 | 23 | 110 | 27 | 160 | 93 | 58.13% | 67 |
| 3 | `reflect` | 12 | 22 | 79 | 29 | 130 | 76 | 58.46% | 54 |
| 4 | `logging` | 3 | 27 | 108 | 34 | 169 | 102 | 60.36% | 67 |
| 5 | `network` | 24 | 114 | 460 | 118 | 692 | 430 | 62.14% | 262 |
| 6 | `app` | 14 | 59 | 270 | 49 | 378 | 241 | 63.76% | 137 |
| 7 | `concurrency` | 19 | 83 | 457 | 60 | 600 | 398 | 66.33% | 202 |
| 8 | `tools` | 13 | 43 | 172 | 155 | 370 | 251 | 67.84% | 119 |
| 9 | `net` | 3 | 11 | 36 | 23 | 70 | 48 | 68.57% | 22 |
| 10 | `metrics` | 3 | 13 | 54 | 7 | 74 | 51 | 68.92% | 23 |
| 11 | `go` | 13 | 41 | 231 | 120 | 392 | 274 | 69.90% | 118 |
| 12 | `debug` | 14 | 54 | 201 | 94 | 349 | 249 | 71.35% | 100 |
| 13 | `os` | 27 | 121 | 382 | 67 | 570 | 410 | 71.93% | 160 |
| 14 | `rpc` | 8 | 24 | 82 | 16 | 122 | 89 | 72.95% | 33 |
| 15 | `json` | 19 | 31 | 136 | 63 | 230 | 169 | 73.48% | 61 |
| 16 | `media` | 25 | 167 | 486 | 125 | 778 | 584 | 75.06% | 194 |
| 17 | `storage` | 7 | 45 | 243 | 16 | 304 | 231 | 75.99% | 73 |
| 18 | `relay` | 4 | 10 | 18 | 2 | 30 | 23 | 76.67% | 7 |
| 19 | `distributed` | 11 | 39 | 167 | 29 | 235 | 183 | 77.87% | 52 |
| 20 | `encoding` | 7 | 11 | 61 | 19 | 91 | 73 | 80.22% | 18 |
| 21 | `rd_net` | 4 | 21 | 80 | 3 | 104 | 84 | 80.77% | 20 |
| 22 | `root` | 36 | 9 | 32 | 8 | 49 | 40 | 81.63% | 9 |
| 23 | `error` | 8 | 35 | 107 | 71 | 213 | 175 | 82.16% | 38 |
| 24 | `p2p` | 13 | 50 | 188 | 45 | 283 | 234 | 82.69% | 49 |
| 25 | `bento` | 50 | 271 | 824 | 204 | 1299 | 1080 | 83.14% | 219 |
| 26 | `compress` | 7 | 3 | 0 | 9 | 12 | 10 | 83.33% | 2 |
| 27 | `bufio` | 9 | 10 | 52 | 13 | 75 | 64 | 85.33% | 11 |
| 28 | `path` | 2 | 3 | 1 | 31 | 35 | 31 | 88.57% | 4 |
| 29 | `platform` | 12 | 3 | 6 | 62 | 71 | 64 | 90.14% | 7 |
| 30 | `frame` | 2 | 5 | 11 | 4 | 20 | 19 | 95.00% | 1 |
| 31 | `math` | 2 | 5 | 24 | 58 | 87 | 83 | 95.40% | 4 |
| 32 | `hash` | 8 | 9 | 57 | 6 | 72 | 69 | 95.83% | 3 |
| 33 | `cache` | 10 | 18 | 124 | 2 | 144 | 139 | 96.53% | 5 |
| 34 | `resilience` | 5 | 9 | 15 | 8 | 32 | 31 | 96.88% | 1 |
| 35 | `container` | 5 | 5 | 41 | 5 | 51 | 51 | 100.00% | 0 |
| — | `core` | 2 | 0 | 0 | 0 | 0 | 0 | —（转发头） | 0 |
| — | `scheduler` | 1 | 0 | 0 | 0 | 0 | 0 | —（转发头） | 0 |

## 3. 覆盖率 < 50% 的模块

| 模块 | 公开 API | 被测试引用 | 覆盖率 | 未引用 |
|---|---:|---:|---:|---:|
| `tunnel` | 143 | 68 | 47.55% | 75 |

`tunnel` 的缺口集中在 `MuxSession`（mux 会话生命周期/流控接口几乎全部未直接引用）、`TunnelClient`/`TunnelServer` 的配置与内部访问器（`online`、`subdomain`、`draining`、`bytes_in` 等），以及 `Hello`/`HelloAck` 等握手结构。测试主要覆盖了 `TcpConn`/`TcpListener`、帧编解码与 `TunnelServer::Start/Stop` 等主路径。

### 3.1 覆盖率 50%–65% 的观察名单

| 模块 | 公开 API | 被测试引用 | 覆盖率 | 未引用 |
|---|---:|---:|---:|---:|
| `config` | 160 | 93 | 58.13% | 67 |
| `reflect` | 130 | 76 | 58.46% | 54 |
| `logging` | 169 | 102 | 60.36% | 67 |
| `network` | 692 | 430 | 62.14% | 262 |
| `app` | 378 | 241 | 63.76% | 137 |

## 4. 完全无引用的公开 API 样本（每模块最多 10 个）

全库共 2217 个 API 在测试源码中没有直接名字引用；其中 2147 个连宽松名字匹配都没有，其余 70 个只是出现了同名文本但不在有效调用/类型上下文。以下按模块列样本。

### `tunnel`（未引用 75 / 143）

- **type**：`go2cpp::tunnel::MuxConfig`、`go2cpp::tunnel::MuxSession`、`go2cpp::tunnel::MuxStream`
- **method**：`go2cpp::tunnel::MuxStream::Write`、`go2cpp::tunnel::MuxStream::id`、`go2cpp::tunnel::TunnelClient::data_connections`、`go2cpp::tunnel::TunnelClient::online`、`go2cpp::tunnel::TunnelClient::server_draining`、`go2cpp::tunnel::TunnelClient::set_event_handler`、`go2cpp::tunnel::TunnelClient::subdomain`

### `config`（未引用 67 / 160）

- **type**：`go2cpp::config::AutoConfigCanceller`、`go2cpp::config::AutoConfigRegistrar`
- **method**：`go2cpp::config::ConfigVarBase::ApplyString`、`go2cpp::config::ConfigVarBase::FromString`、`go2cpp::config::ConfigVarBase::HasPending`、`go2cpp::config::ConfigVarBase::ToString`、`go2cpp::config::ConfigVarBase::ValidateString`、`go2cpp::config::ConfigVarBase::description`、`go2cpp::config::ConfigVarBase::name`、`go2cpp::config::IniFile::Load`

### `reflect`（未引用 54 / 130）

- **type**：`go2cpp::reflect::FieldOps`、`go2cpp::reflect::HasFieldList`
- **method**：`go2cpp::reflect::Buffer::Cursor`、`go2cpp::reflect::Buffer::GetStringView`、`go2cpp::reflect::Buffer::ReadPosition`、`go2cpp::reflect::Buffer::Skip`、`go2cpp::reflect::FieldOps::bool`、`go2cpp::reflect::FieldOps::size_t`、`go2cpp::reflect::FieldOps::void`
- **function**：`go2cpp::reflect::ReadJson`

### `logging`（未引用 67 / 169）

- **type**：`go2cpp::log::CallbackSink`、`go2cpp::log::LogLine`、`go2cpp::log::LogStream`、`go2cpp::log::LogStreamBuf`、`go2cpp::log::StderrSink`、`go2cpp::log::StdoutSink`
- **method**：`go2cpp::log::LogFilter::Accept`、`go2cpp::log::LogRecord::File`、`go2cpp::log::LogRecord::Function`、`go2cpp::log::MinimumLevelFilter::Accept`

### `network`（未引用 262 / 692）

- **type**：`go2cpp::net::IPAddress`、`go2cpp::net::UnknownAddress`
- **method**：`go2cpp::net::Address::operator!=`、`go2cpp::net::Address::operator<`、`go2cpp::net::Address::operator==`、`go2cpp::net::IPAddress::broadcast_address`、`go2cpp::net::IPAddress::network_address`、`go2cpp::net::IPAddress::set_port`、`go2cpp::net::IPAddress::subnet_mask`、`go2cpp::net::IPv4Address::set_port`

### `app`（未引用 137 / 378）

- **type**：`go2cpp::app::BentoLinkTransport`
- **method**：`go2cpp::app::BentoLinkTransport::Describe`、`go2cpp::app::BentoLinkTransport::OnLinkData`、`go2cpp::app::BentoLinkTransport::Read`、`go2cpp::app::BentoLinkTransport::WriteAll`、`go2cpp::app::BentoLinkTransport::channel`、`go2cpp::app::BentoLinkTransport::closed`、`go2cpp::app::BentoLinkTransport::pending`、`go2cpp::app::Event::Describe`、`go2cpp::app::bento_bridge::Decoder::NextView`

### `concurrency`（未引用 202 / 600）

- **type**：`go2cpp::ChannelCloseResult`
- **method**：`go2cpp::SelectValue::As`、`go2cpp::SelectValue::FromAny`、`go2cpp::SelectValue::Get`、`go2cpp::SelectValue::GetMutable`、`go2cpp::SelectValue::HasValue`、`go2cpp::SelectValue::Take`、`go2cpp::SelectValue::ToAny`、`go2cpp::SelectValue::Type`、`go2cpp::SelectValue::operator bool`

### `tools`（未引用 119 / 370）

- **method**：`go2cpp::bytes::Buffer::Bytes_`、`go2cpp::bytes::Buffer::Cap`、`go2cpp::bytes::Buffer::FromString`、`go2cpp::bytes::Buffer::Grow`、`go2cpp::bytes::Buffer::Len`、`go2cpp::bytes::Buffer::Raw`、`go2cpp::bytes::Buffer::Seek`、`go2cpp::bytes::Buffer::WriteRune`
- **function**：`go2cpp::bytes::ContainsRune`、`go2cpp::bytes::IndexByte`

### `net`（未引用 22 / 70）

- **type**：`go2cpp::net::ReorderStats`、`go2cpp::net::SimulatedPacketTrace`
- **method**：`go2cpp::net::ReorderHistogram::max_seq_seen_time_ms`、`go2cpp::net::SimulatedNetwork::ClearTrace`、`go2cpp::net::SimulatedNetwork::LatencyPercentile`、`go2cpp::net::SimulatedNetwork::ResetStats`、`go2cpp::net::SimulatedNetwork::SetReceiveBufferSize`
- **function**：`go2cpp::net::Clamp01`、`go2cpp::net::FiniteOrZero`、`go2cpp::net::NormalizeConfig`

### `metrics`（未引用 23 / 74）

- **type**：`go2cpp::metrics::prom::Exporter`、`go2cpp::metrics::prom::Label`
- **method**：`go2cpp::metrics::Metric::Help`、`go2cpp::metrics::PrometheusEndpoint::Matches`、`go2cpp::metrics::PrometheusEndpoint::options`、`go2cpp::metrics::PrometheusEndpoint::registry`、`go2cpp::metrics::prom::LabelView::From`、`go2cpp::metrics::prom::LabelView::begin`、`go2cpp::metrics::prom::LabelView::end`
- **function**：`go2cpp::metrics::MetricTypeName`

### `go`（未引用 118 / 392）

- **type**：`go2cpp::go::CancelContext`、`go2cpp::go::crypto::rand::OsSource`
- **method**：`go2cpp::go::CancelContext::operator bool`、`go2cpp::go::Chan::Cap`、`go2cpp::go::Chan::SendCase`、`go2cpp::go::Chan::SendCtx`、`go2cpp::go::Chan::operator bool`、`go2cpp::go::crypto::rand::OsSource::Read`
- **function**：`go2cpp::go::ErrCanceled`、`go2cpp::go::WithCancelCause`

### `debug`（未引用 100 / 349）

- **type**：`go2cpp::debug::BreakpointHit`、`go2cpp::debug::DumpCommand`
- **method**：`go2cpp::debug::BreakpointSpec::operator==`、`go2cpp::debug::DebugBreakpoints::DumpText`、`go2cpp::debug::DebugBreakpoints::ShouldStop`、`go2cpp::debug::DumpPayload::Unavailable`、`go2cpp::debug::TextDump::Raw`、`go2cpp::debug::TextDump::str`
- **function**：`go2cpp::debug::AppendConsistency`、`go2cpp::debug::JsonConsistency`

### `os`（未引用 160 / 570）

- **type**：`go2cpp::os::AsyncIoBinding`、`go2cpp::os::DirEntry`、`go2cpp::os::IoCapability`
- **method**：`go2cpp::os::File::operator=`、`go2cpp::os::FileStatus::operator bool`、`go2cpp::os::MessageChannel::SetFraming`、`go2cpp::os::MessageChannel::framing`、`go2cpp::os::MessageChannel::options`、`go2cpp::os::Pipe::operator=`、`go2cpp::os::SocketPair::operator=`

### `rpc`（未引用 33 / 122）

- **type**：`go2cpp::rpc::ClientStream`、`go2cpp::rpc::PendingCall`
- **method**：`go2cpp::rpc::Client::AsyncCall`、`go2cpp::rpc::Client::timeout`、`go2cpp::rpc::ClientStream::id`、`go2cpp::rpc::PendingCall::Cancel`、`go2cpp::rpc::PendingCall::Wait`、`go2cpp::rpc::PendingCall::done`、`go2cpp::rpc::PendingCall::id`、`go2cpp::rpc::PendingCall::valid`

### `json`（未引用 61 / 230）

- **type**：`go2cpp::json::AutoPolicy`、`go2cpp::json::CompactPolicy`、`go2cpp::json::InlinePolicy`、`go2cpp::json::StdPolicy`、`go2cpp::json::core::DecimalError`
- **method**：`go2cpp::json::core::Decimal::operator!=`、`go2cpp::json::core::Decimal::operator<`、`go2cpp::json::core::Decimal::operator<=`、`go2cpp::json::core::Decimal::operator==`、`go2cpp::json::core::Decimal::operator>`

### `media`（未引用 194 / 778）

- **type**：`go2cpp::media::AudioDecoder`、`go2cpp::media::AudioEncoder`、`go2cpp::media::AudioSampleFormat`、`go2cpp::media::AudioSink`、`go2cpp::media::AudioSource`、`go2cpp::media::InProcessAudioLink`、`go2cpp::media::ReassembledAudio`
- **method**：`go2cpp::media::AudioFormat::BytesPerSample`、`go2cpp::media::AudioFormat::operator!=`、`go2cpp::media::AudioFormat::operator==`

### `storage`（未引用 73 / 304）

- **type**：`go2cpp::storage::ExecResult`、`go2cpp::storage::Rows`
- **method**：`go2cpp::storage::Error::ExtendedCode`、`go2cpp::storage::Error::IsConstraint`、`go2cpp::storage::Error::operator bool`、`go2cpp::storage::Result::operator bool`、`go2cpp::storage::Stmt::Valid`、`go2cpp::storage::Stmt::operator=`、`go2cpp::storage::Value::BlobData`、`go2cpp::storage::Value::Bool`

### `relay`（未引用 7 / 30）

- **type**：`go2cpp::relay::SpliceConfig`、`go2cpp::relay::SpliceStats`
- **method**：`go2cpp::relay::SplicePipe::Config`、`go2cpp::relay::SplicePipe::Supported`、`go2cpp::relay::SplicePipe::UnsupportedReason`、`go2cpp::relay::Stream::NativeFd`
- **function**：`go2cpp::relay::SpliceEnabledFromEnv`

### `distributed`（未引用 52 / 235）

- **type**：`go2cpp::distributed::ICoordinator`
- **method**：`go2cpp::distributed::Candidate::Renew`、`go2cpp::distributed::Candidate::epoch`、`go2cpp::distributed::Candidate::leader_id`、`go2cpp::distributed::Candidate::node`、`go2cpp::distributed::Candidate::operator=`、`go2cpp::distributed::Candidate::remaining`、`go2cpp::distributed::Coordinator::options`、`go2cpp::distributed::Coordinator::snapshot_path`、`go2cpp::distributed::LockHandle::operator=`

### `encoding`（未引用 18 / 91）

- **type**：`go2cpp::encoding::Base64DecodeResult`、`go2cpp::encoding::BinaryValue`、`go2cpp::encoding::CsvReadResult`
- **method**：`go2cpp::encoding::Base64DecodeResult::operator bool`、`go2cpp::encoding::BinaryValue::operator bool`、`go2cpp::encoding::CsvReadResult::operator bool`、`go2cpp::encoding::CsvReader::Line`、`go2cpp::encoding::CsvReader::Offset`、`go2cpp::encoding::CsvWriter::Flush`、`go2cpp::encoding::CsvWriter::IsValidDelimiter`

### `rd_net`（未引用 20 / 104）

- **type**：`rd::net::ProtocolAttachment`、`rd::net::StreamProtocol`
- **method**：`rd::net::EventLoop::AttachStream`、`rd::net::EventLoop::timer_count`、`rd::net::ProtocolContext::LocalEndpoint`、`rd::net::RttEstimator::params`、`rd::net::StreamProtocol::OnAttached`、`rd::net::StreamProtocol::OnClosed`、`rd::net::StreamProtocol::OnData`、`rd::net::StreamProtocol::OnDetached`

### `root`（未引用 9 / 49）

- **type**：`go2cpp::sync::WaitBackend`、`go2cpp::sync::WaiterCandidate`
- **method**：`go2cpp::sync::WaitBackend::Park`、`go2cpp::sync::WaitBackend::ParkForCleanup`、`go2cpp::sync::WaitBackend::Wake`、`go2cpp::sync::WaitGroup::done`
- **function**：`go2cpp::sync::CreateWaitBackend`、`go2cpp::sync::ResetWaitBackendFactory`、`go2cpp::sync::SetWaitBackendFactory`

### `error`（未引用 38 / 213）

- **type**：`go2cpp::error::ArgumentError`、`go2cpp::error::FormatError`、`go2cpp::error::IOError`、`go2cpp::error::OutOfRangeError`、`go2cpp::error::TimeoutError`
- **function**：`go2cpp::error::PosixErrnoCategory`、`go2cpp::error::ToWin32Error`、`go2cpp::error::ToWinSockError`、`go2cpp::error::Win32Category`、`go2cpp::error::WinSockCategory`

### `p2p`（未引用 49 / 283）

- **type**：`go2cpp::p2p::EndpointHash`
- **method**：`go2cpp::p2p::Candidate::operator!=`、`go2cpp::p2p::Candidate::operator==`、`go2cpp::p2p::Endpoint::Hash`、`go2cpp::p2p::Endpoint::operator!=`、`go2cpp::p2p::Endpoint::operator<`、`go2cpp::p2p::Endpoint::operator==`、`go2cpp::p2p::EndpointHash::operator()`
- **function**：`go2cpp::p2p::MakeFoundation`、`go2cpp::p2p::ParseCandidateType`

### `bento`（未引用 219 / 1299）

- **type**：`go2cpp::bento::app::BackupResult`、`go2cpp::bento::app::BackupStats`、`go2cpp::bento::app::SessionChannel`
- **method**：`go2cpp::bento::app::BackupResult::ok`、`go2cpp::bento::app::CapabilityItem::degraded`、`go2cpp::bento::app::CapabilityItem::unavailable`、`go2cpp::bento::app::FileBrowser::options`
- **function**：`go2cpp::bento::app::FileEntryTypeToString`、`go2cpp::bento::app::HttpMethodToString`、`go2cpp::bento::app::RemoteVerifyModeToString`

### `compress`（未引用 2 / 12）

- **function**：`go2cpp::compress::ErrInternal`、`go2cpp::compress::IsValidLevel`

### `bufio`（未引用 11 / 75）

- **type**：`go2cpp::bufio::ReadRuneResult`
- **method**：`go2cpp::bufio::ByteSpan::operator[]`、`go2cpp::bufio::ReadRuneResult::ok`、`go2cpp::bufio::ReadRuneResult::operator bool`、`go2cpp::bufio::Result::ValueOr`、`go2cpp::bufio::Result::operator bool`、`go2cpp::bufio::Scanner::Split`
- **function**：`go2cpp::bufio::ErrNegativeCount`、`go2cpp::bufio::ScanLines`、`go2cpp::bufio::ScanWords`

### `path`（未引用 4 / 35）

- **type**：`go2cpp::path::MatchResult`
- **method**：`go2cpp::path::MatchResult::operator bool`
- **function**：`go2cpp::path::Filepath::JoinElements`、`go2cpp::path::JoinElements`

### `platform`（未引用 7 / 71）

- **type**：`go2cpp::platform::CpuFeature`
- **function**：`GetSockOpt`、`SetSockOpt`、`go2cpp::platform::CpuInit`、`go2cpp::platform::CpuSupports`、`go2cpp::platform::CpuSupportsAvx2`、`readv`

### `frame`（未引用 1 / 20）

- **function**：`go2cpp::frame::Crc32IeeeFrameChecksum`

### `math`（未引用 4 / 87）

- **type**：`go2cpp::math::InfConstant`
- **method**：`go2cpp::math::InfConstant::operator double`、`go2cpp::math::InfConstant::operator()`、`go2cpp::rand::span::operator[]`

### `hash`（未引用 3 / 72）

- **method**：`go2cpp::hash::ByteSpan::operator[]`、`go2cpp::hash::Sha256::HardwareAccelerated`、`go2cpp::hash::Table::operator[]`

### `cache`（未引用 5 / 144）

- **method**：`go2cpp::cache::CacheStats::MissRate`、`go2cpp::cache::StatsRecorder::RecordGhostHit`、`go2cpp::cache::StatsRecorder::RecordRejection`、`go2cpp::cache::ThreadSafeCache::Clear`、`go2cpp::cache::Workload::kind`

### `resilience`（未引用 1 / 32）

- **type**：`go2cpp::resilience::RetryResult`

### `container`（未引用 0 / 51）

- （无）

### `core`

- 转发头，无公开符号。

### `scheduler`

- 转发头，无公开符号。

## 5. 数据校验

- **可复现性**：同一快照连续运行两次，`api_cov.json` md5 均为 `61f6920e11001be0562abdcbc255c694`，字节级一致。
- **总量核对**：各模块 API 数之和 = 8434；各模块被引用数之和 = 6217；未引用之和 = 2217。
- **正例抽查（12 条）**：12/12 在测试中命中真实调用，例如 `rpc::ServiceRegistry::Freeze`（`tests/rpc/test_rpc_protocol.cpp` 的 `registry.Freeze()`）、`bento::TokenPairing::IsValidToken`（`tests/bento/test_token_pairing.cpp`）、`media::MediaSender::codec_name`（`tests/media/test_e2e.cpp`）。
- **反例抽查（12 条）**：10 条确认测试源码中无任何名字出现；1 条 `bento::FirstComeControlPolicy::Decide` 是测试内的 override 实现（漏计，属 §1.3 第 2 条）；1 条 `Future::WaitUntil` 的宽松匹配来自另一个自由函数 `WaitUntil`（严格口径正确排除）。
- **规则迭代记录**：初版把构造函数初始化列表项（`capacity_`、`m_next`）误判为方法，又把 `bento::app::ZipWriter` 这类变量声明（`ZipWriter writer;`）漏判为未引用；修正后缓存模块假方法清零，`ZipWriter` 由 0 引用变为 5 个测试文件引用。

## 6. 不可静态统计 / 已知缺口

- **宏生成类型**：扫描全部公开头的 `#define ... class/struct`，未发现宏生成类，故无“完全不可静态统计”的模块。
- **嵌套类型/模板特化**：类内 `struct`/`class` 与模板特化未单列，按粗略对比约 285 处类定义未被计入（如 `ArcCache::Entry`、`Channel::PendingSend`、`TypeTraits` 的多个特化）。其中不少是私有实现细节，未逐个人工区分；若全部计入，API 总数会上升，覆盖率排序基本不变。
- **类外成员定义**：本仓库公开头以类内 inline 定义为主；静态检查未发现 `Class::Method` 被泄漏记为 function 的情况（0 条）。
- **平台兼容层**：`platform/net_types.hpp` 为 Windows 提供的 POSIX 替身（`readv`/`writev`/`poll`/`fsync` 等）与全局 `Send`/`Recv` 包装被计入 platform 的 function；`network/hook.hpp` 的 `read_f`/`write_f` 等是真实的直通 API，保留统计。
- **解析告警**：413 个公开头文件均未出现括号不平衡或解析异常（warnings=0）。
- **`core` / `scheduler`**：目录下只有 132–144 字节的转发头，没有公开符号，不参与覆盖率排序。
- **`root`**：`include/go2cpp/*.hpp` 顶层头，含 `sync.hpp` 等实体定义与一批兼容转发头，因此有 9 个 type 参与统计。

## 7. 复现方法

统计器是一个一次性 Python 脚本（只读 `include/go2cpp` 与 `tests`，不修改代码），核心规则即 §1.1/§1.2；运行环境为 WSL 的 Python 3.12，单次扫描约 3 秒。若需复跑：按 §1.1 提取符号、按 §1.2 在测试源码上做名字/上下文匹配，即可得到同一快照；本报告保留 `api_cov.json` 的 md5 以便核对（快照文件本身为一次性中间产物）。
