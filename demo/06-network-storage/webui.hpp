/**
 * @file webui.hpp
 * @brief demo 06 的内嵌 Web UI（暗色、500ms 轮询、全部相对路径）。
 *
 * ## 设计约束
 * - 单文件、零外部依赖（无 CDN、无字体、无框架），断网也能完整渲染；
 * - 所有请求都用 `./api/...` 相对路径：直接访问 30306 与反向代理到
 *   `/demo/06/` 都能工作；
 * - 首屏是静态 HTML，不用等 JS 就有内容（不白屏）；JS 只做增量更新；
 * - 6 张卡片：HTTP/1.1、HTTP/2（含多路复用对照）、epoll、SQLite（含索引
 *   前后对比）、KV（含 compaction 阶段）、公网探针（含 TLS 记录探测）；
 * - 每张卡片都标注**数据来源 file:line**，方便评审对照基座源码；
 * - 底部是请求日志表 + 延迟分布柱状图 + 一键全跑汇总表。
 *
 * ## 数据流
 * `refresh()` 每 500ms 并行拉 `./api/state` 与 `./api/logs`，整页只改
 * 文本/宽度/表格，不重建 DOM；任何 fetch 失败只把状态点改成 offline，
 * 页面内容保持可读。
 */

#pragma once

namespace demo06 {

/// @brief 内嵌首页（`GET /`）。
inline constexpr const char* kIndexHtml = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Go2Cpp · 网络 + 存储演示台 (demo 06)</title>
<style>
:root{
  --bg:#080c14; --panel:#101726; --panel2:#0b111c; --line:#1d2a3f;
  --text:#e6edf7; --muted:#8b9bb4; --dim:#5d6d85;
  --accent:#4cc2ff; --green:#3ddc97; --red:#ff6b81; --amber:#ffc857; --violet:#a78bfa;
}
*{box-sizing:border-box}
body{margin:0;background:radial-gradient(1200px 700px at 15% -10%,#16233a 0%,var(--bg) 55%);
  color:var(--text);font:14px/1.5 "Segoe UI",system-ui,-apple-system,"PingFang SC",sans-serif;min-height:100vh}
header{display:flex;align-items:center;justify-content:space-between;gap:16px;
  padding:16px 26px;border-bottom:1px solid var(--line);background:rgba(8,12,20,.78);
  backdrop-filter:blur(8px);position:sticky;top:0;z-index:5}
h1{font-size:18px;margin:0;letter-spacing:.4px}
h1 span{color:var(--accent)}
.sub{color:var(--muted);font-size:12px;margin-top:3px}
.badge{display:inline-flex;align-items:center;gap:7px;padding:5px 12px;border-radius:999px;
  background:var(--panel);border:1px solid var(--line);color:var(--muted);font-size:12px;white-space:nowrap}
.dot{width:8px;height:8px;border-radius:50%;background:var(--muted)}
.dot.live{background:var(--green);box-shadow:0 0 10px var(--green)}
.dot.busy{background:var(--amber);box-shadow:0 0 10px var(--amber)}
.dot.off{background:var(--red);box-shadow:0 0 10px var(--red)}
main{max-width:1340px;margin:0 auto;padding:20px 24px 60px}
.toolbar{display:flex;flex-wrap:wrap;gap:10px;align-items:center;margin-bottom:16px}
button{font:inherit;color:var(--text);background:#0a101b;border:1px solid var(--line);
  border-radius:9px;padding:8px 12px;cursor:pointer;transition:border-color .15s,filter .15s}
button:hover{filter:brightness(1.15)}
button:disabled{opacity:.45;cursor:not-allowed;filter:none}
button.primary{background:linear-gradient(180deg,#1c8fd0,#126aa0);border-color:#2589c2;font-weight:600}
button.ghost{color:var(--muted)}
button.small{padding:5px 9px;font-size:12px}
input,select{font:inherit;color:var(--text);background:#080e18;border:1px solid var(--line);
  border-radius:8px;padding:7px 9px;outline:none;min-width:0}
input:focus,select:focus{border-color:var(--accent);box-shadow:0 0 0 3px rgba(76,194,255,.12)}
.grid{display:grid;gap:14px}
.cards{grid-template-columns:repeat(3,minmax(0,1fr))}
.card{background:linear-gradient(180deg,var(--panel),var(--panel2));border:1px solid var(--line);
  border-radius:14px;padding:14px 16px;box-shadow:0 8px 28px rgba(0,0,0,.28);min-width:0}
.card h2{margin:0;font-size:13px;letter-spacing:1.2px;text-transform:uppercase;color:var(--muted);
  font-weight:600;display:flex;align-items:center;justify-content:space-between;gap:8px}
.card .hint{color:var(--dim);font-size:11.5px;margin:6px 0 4px;line-height:1.55;min-height:30px}
.src{color:var(--dim);font-size:10.5px;margin:0 0 10px;font-family:ui-monospace,SFMono-Regular,Menlo,monospace;
  letter-spacing:.1px;opacity:.9;word-break:break-all}
.src b{color:#7f9bc0;font-weight:500;font-family:inherit}
.metrics{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:8px}
.metric{background:rgba(255,255,255,.018);border:1px solid var(--line);border-radius:10px;padding:8px 10px}
.metric .k{font-size:10.5px;color:var(--muted);letter-spacing:.4px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.metric .v{font-size:19px;font-weight:700;margin-top:3px;font-variant-numeric:tabular-nums;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.metric .v small{font-size:10.5px;color:var(--muted);font-weight:400;margin-left:2px}
.good{color:var(--green)} .bad{color:var(--red)} .warn{color:var(--amber)}
.accent{color:var(--accent)} .violet{color:var(--violet)}
.row{display:flex;gap:8px;flex-wrap:wrap;align-items:center;margin-top:10px}
.row label{font-size:11px;color:var(--muted);white-space:nowrap}
table{width:100%;border-collapse:collapse;font-size:12px;font-variant-numeric:tabular-nums}
th,td{text-align:left;padding:6px 8px;border-bottom:1px solid var(--line);white-space:nowrap}
th{color:var(--muted);font-weight:600;font-size:10.5px;letter-spacing:.5px;background:var(--panel)}
tbody tr:hover{background:rgba(76,194,255,.05)}
.tbl-wrap{max-height:240px;overflow:auto;border:1px solid var(--line);border-radius:9px;margin-top:10px}
.pill{padding:2px 7px;border-radius:999px;font-size:10.5px;border:1px solid var(--line)}
.pill.ok{color:var(--green);border-color:#1d5b45;background:#0e2a20}
.pill.fail{color:var(--red);border-color:#5d2331;background:#2a0f16}
.pill.idle{color:var(--muted)}
.bars{display:flex;flex-direction:column;gap:5px;margin-top:10px}
.bar-row{display:grid;grid-template-columns:84px 1fr 62px;gap:8px;align-items:center;font-size:11px;color:var(--muted)}
.bar-track{height:8px;background:#1a2334;border-radius:99px;overflow:hidden}
.bar-fill{height:100%;width:0%;border-radius:99px;background:linear-gradient(90deg,#4cc2ff,#a78bfa);transition:width .35s}
.bar-fill.close{background:linear-gradient(90deg,#ffc857,#ff8a5b)}
.bar-val{text-align:right;font-variant-numeric:tabular-nums;color:var(--text)}
canvas{width:100%;height:200px;display:block}
.big{grid-template-columns:1.05fr .95fr}
.panel{background:linear-gradient(180deg,var(--panel),var(--panel2));border:1px solid var(--line);
  border-radius:14px;padding:16px 18px;box-shadow:0 8px 28px rgba(0,0,0,.25);min-width:0}
.panel h2{margin:0 0 12px;font-size:13px;letter-spacing:1.4px;text-transform:uppercase;color:var(--muted);font-weight:600}
.steps{max-height:340px;overflow:auto;margin-top:6px}
.summary td.detail{white-space:normal;color:#c9d6e8;max-width:260px}
.footer{margin-top:16px;color:var(--dim);font-size:11.5px;display:flex;justify-content:space-between;gap:12px;flex-wrap:wrap}
code{background:#080e18;border:1px solid var(--line);border-radius:5px;padding:1px 5px;color:#9fd6ff;font-size:11.5px}
.note{color:var(--dim);font-size:11px;line-height:1.6;margin-top:8px}
.plan{font-family:ui-monospace,SFMono-Regular,Menlo,monospace;font-size:10.5px;color:#9fd6ff;
  background:#080e18;border:1px solid var(--line);border-radius:7px;padding:5px 7px;margin-top:6px;
  line-height:1.5;word-break:break-all}
.plan span{color:var(--dim)}
.err{color:var(--red);font-size:11.5px;margin-top:6px;min-height:15px;word-break:break-all}
@media(max-width:1100px){.cards{grid-template-columns:repeat(2,minmax(0,1fr))}}
@media(max-width:720px){.cards{grid-template-columns:1fr}.big{grid-template-columns:1fr}.metrics{grid-template-columns:repeat(2,minmax(0,1fr))}}
</style>
</head>
<body>
<header>
  <div>
    <h1>Go2Cpp <span>· 网络 + 存储演示台</span></h1>
    <div class="sub">HTTP/1.1 · HTTP/2 · epoll · SQLite · KV —— 全部调用项目基座，无 mock；每卡标注数据来源</div>
  </div>
  <div style="display:flex;gap:10px;align-items:center;flex-wrap:wrap">
    <span class="badge"><i id="dot" class="dot"></i><span id="stage">idle</span></span>
    <span class="badge">:30306</span>
  </div>
</header>
<main>
  <div class="toolbar">
    <button class="primary" id="runAll">一键全跑（5 张卡）</button>
    <button class="ghost" id="reset">清空结果</button>
    <span class="badge" id="genBadge">第 0 轮</span>
    <span class="badge" id="lastError" style="display:none"></span>
    <span style="flex:1"></span>
    <span class="note" style="margin:0">每 500ms 自动刷新 · 数据全部来自本机真实调用</span>
  </div>

  <section class="grid cards" style="margin-bottom:14px">
    <!-- 1. HTTP/1.1 -->
    <div class="card">
      <h2>① HTTP/1.1 并发矩阵 <span class="badge" id="netState">idle</span></h2>
      <div class="hint">基座 <code>http::Client</code> 打真实目标；每档分别跑 keep-alive 与 close，比较 P50/P99。</div>
      <div class="src"><b>数据来源</b> net_bench.cpp:501 RunHttp1Matrix · <b>基座</b> http.hpp:487 http::Client（get:494）</div>
      <div class="metrics">
        <div class="metric"><div class="k">完成 / 计划</div><div class="v accent" id="netDone">0<small>/0</small></div></div>
        <div class="metric"><div class="k">成功</div><div class="v good" id="netOk">0</div></div>
        <div class="metric"><div class="k">失败</div><div class="v bad" id="netFail">0</div></div>
        <div class="metric"><div class="k">当前 P50</div><div class="v" id="netP50">-<small>ms</small></div></div>
        <div class="metric"><div class="k">当前 P99</div><div class="v" id="netP99">-<small>ms</small></div></div>
        <div class="metric"><div class="k">当前吞吐</div><div class="v warn" id="netTp">-<small>req/s</small></div></div>
      </div>
      <div class="row">
        <label>目标</label><input id="netUrl" style="flex:1;min-width:150px" value="http://127.0.0.1:30080/healthz">
      </div>
      <div class="row">
        <label>并发</label><input id="netConcs" style="width:88px" value="1,10,50,100">
        <label>每档</label><input id="netCount" type="number" style="width:64px" value="100" min="1" max="1000">
        <label>超时</label><input id="netTimeout" type="number" style="width:64px" value="3000" min="100" max="30000">
        <label>重试</label><input id="netRetry" type="number" style="width:48px" value="0" min="0" max="5">
        <button class="small" id="netRun">跑压测</button>
      </div>
      <div class="err" id="netErr"></div>
      <div class="bars" id="netBars"></div>
    </div>

    <!-- 2. HTTP/2 + 多路复用 -->
    <div class="card">
      <h2>② HTTP/2 vs HTTP/1.1 <span class="badge" id="h2State">idle</span></h2>
      <div class="hint">基座 <code>http2::Connection</code> 客户端+服务端经 <code>MemoryTransport</code> 回环；同一连接开多流，对照 HTTP/1.1 单连接串行的队头阻塞。</div>
      <div class="src"><b>数据来源</b> net_bench.cpp:872 RunH2Comparison · :558 RunH2MuxExperiment · <b>基座</b> http2/connection.hpp:243 · transport.hpp:140</div>
      <div class="metrics">
        <div class="metric"><div class="k">HTTP/1.1 平均</div><div class="v" id="h1Avg">-<small>ms</small></div></div>
        <div class="metric"><div class="k">HTTP/2 平均</div><div class="v accent" id="h2Avg">-<small>ms</small></div></div>
        <div class="metric"><div class="k">HTTP/2 P99</div><div class="v" id="h2P99">-<small>ms</small></div></div>
        <div class="metric"><div class="k">HTTP/2 线上字节</div><div class="v violet" id="h2Bytes">-</div></div>
        <div class="metric"><div class="k">头压缩收益</div><div class="v good" id="h2Ratio">-<small>x</small></div></div>
        <div class="metric"><div class="k">请求数</div><div class="v" id="h2Reqs">0</div></div>
        <div class="metric"><div class="k">H1 快请求完成</div><div class="v bad" id="muxH1">-<small>ms</small></div></div>
        <div class="metric"><div class="k">H2 快流完成</div><div class="v good" id="muxH2">-<small>ms</small></div></div>
        <div class="metric"><div class="k">快流完成提速</div><div class="v warn" id="muxSpeed">-<small>x</small></div></div>
      </div>
      <div class="row">
        <label>每侧请求</label><input id="h2Count" type="number" style="width:66px" value="600" min="1" max="20000">
        <label>流数</label><input id="h2Streams" type="number" style="width:52px" value="8" min="2" max="16">
        <label>快流 KiB</label><input id="h2Body" type="number" style="width:52px" value="8" min="1" max="16">
        <label>慢流 KiB</label><input id="h2Slow" type="number" style="width:56px" value="128" min="1" max="256">
        <button class="small" id="h2Run">跑对比</button>
      </div>
      <div class="err" id="h2Err"></div>
      <div class="note" id="h2Note">等待运行…</div>
      <div class="note" id="h2MuxNote">多路复用：等待运行…</div>
    </div>

    <!-- 3. epoll -->
    <div class="card">
      <h2>③ epoll IO 多路复用 <span class="badge" id="ioState">idle</span></h2>
      <div class="hint">真实 <code>io::IOBackend</code>：注册一对本地 socket，每轮写 1 字节后统计 <code>wait()</code> 唤醒延迟。</div>
      <div class="src"><b>数据来源</b> net_bench.cpp:1021 RunIoProbe · <b>基座</b> io_backend.hpp:28 io::IOBackend</div>
      <div class="metrics">
        <div class="metric"><div class="k">后端</div><div class="v accent" id="ioBackend" style="font-size:15px">-</div></div>
        <div class="metric"><div class="k">wait 次数</div><div class="v" id="ioWaits">0</div></div>
        <div class="metric"><div class="k">就绪事件</div><div class="v good" id="ioReady">0</div></div>
        <div class="metric"><div class="k">超时</div><div class="v bad" id="ioTimeouts">0</div></div>
        <div class="metric"><div class="k">P50 唤醒</div><div class="v" id="ioP50">-<small>µs</small></div></div>
        <div class="metric"><div class="k">P99 唤醒</div><div class="v" id="ioP99">-<small>µs</small></div></div>
      </div>
      <div class="row">
        <label>轮数</label><input id="ioRounds" type="number" style="width:72px" value="300" min="1" max="5000">
        <button class="small" id="ioRun">跑探针</button>
      </div>
      <div class="err" id="ioErr"></div>
      <div class="note" id="ioNote">等待运行…</div>
    </div>

    <!-- 4. SQLite -->
    <div class="card">
      <h2>④ SQLite 事务 + 索引 <span class="badge" id="sqlState">idle</span></h2>
      <div class="hint">基座 <code>storage::DB</code>（WAL）：单事务 vs 逐条写入；再对同一聚合查询对比「无索引全表扫描 → 建覆盖索引 → 走索引」，并展示 <code>EXPLAIN QUERY PLAN</code>。</div>
      <div class="src"><b>数据来源</b> storage_bench.cpp:196 RunSqliteBench · :300 索引对比 · <b>基座</b> storage/db.hpp:676 storage::DB（Begin:749 / Commit:754）</div>
      <div class="metrics">
        <div class="metric"><div class="k">单事务</div><div class="v good" id="sqlTx">-<small>ms</small></div></div>
        <div class="metric"><div class="k">逐条</div><div class="v bad" id="sqlRow">-<small>ms</small></div></div>
        <div class="metric"><div class="k">加速比</div><div class="v warn" id="sqlSpeed">-<small>x</small></div></div>
        <div class="metric"><div class="k">WAL 大小</div><div class="v violet" id="sqlWal">-</div></div>
        <div class="metric"><div class="k">表内行数</div><div class="v" id="sqlTotal">0</div></div>
        <div class="metric"><div class="k">页数 × 页大小</div><div class="v" id="sqlPages" style="font-size:14px">-</div></div>
        <div class="metric"><div class="k">无索引 P50</div><div class="v bad" id="idxNone">-<small>ms</small></div></div>
        <div class="metric"><div class="k">有索引 P50</div><div class="v good" id="idxWith">-<small>ms</small></div></div>
        <div class="metric"><div class="k">索引提速</div><div class="v warn" id="idxSpeed">-<small>x</small></div></div>
      </div>
      <div class="row">
        <label>每种条数</label><input id="sqlRows" type="number" style="width:82px" value="10000" min="100" max="50000">
        <button class="small" id="sqlRun">跑基准</button>
        <button class="small ghost" id="sqlPageRun">查第 1 页</button>
      </div>
      <div class="err" id="sqlErr"></div>
      <div class="plan"><span>无索引：</span><span id="explainNone">-</span></div>
      <div class="plan"><span>有索引：</span><span id="explainWith">-</span></div>
      <div class="tbl-wrap" style="max-height:150px">
        <table><thead><tr><th>id</th><th>kind</th><th>ms</th><th>payload</th><th>ts</th></tr></thead>
        <tbody id="sqlPage"><tr><td colspan="5" class="pill idle">尚未分页查询</td></tr></tbody></table>
      </div>
      <div class="note" id="sqlNote">等待运行…</div>
    </div>

    <!-- 5. KV -->
    <div class="card">
      <h2>⑤ 自研 KV 引擎 <span class="badge" id="kvState">idle</span></h2>
      <div class="hint">基座 <code>storage::KV</code>：写入 / 随机读 / 遍历 / Flush（MemTable→SSTable）；追加写触发自动 compaction，分阶段展示段数变化。</div>
      <div class="src"><b>数据来源</b> storage_bench.cpp:436 RunKvBench · <b>基座</b> storage/kv.hpp:195 storage::KV（GetStats:157）</div>
      <div class="metrics">
        <div class="metric"><div class="k">写入</div><div class="v accent" id="kvPut">-<small>ms</small></div></div>
        <div class="metric"><div class="k">随机读</div><div class="v" id="kvGet">-<small>ms</small></div></div>
        <div class="metric"><div class="k">遍历</div><div class="v" id="kvScan">-<small>ms</small></div></div>
        <div class="metric"><div class="k">Flush</div><div class="v warn" id="kvFlush">-<small>ms</small></div></div>
        <div class="metric"><div class="k">追写</div><div class="v" id="kvExtra">-<small>ms</small></div></div>
        <div class="metric"><div class="k">SSTable 段</div><div class="v good" id="kvSst">0</div></div>
        <div class="metric"><div class="k">Compaction</div><div class="v violet" id="kvComp">0</div></div>
        <div class="metric"><div class="k">目录字节</div><div class="v" id="kvDir">-</div></div>
        <div class="metric"><div class="k">写键数</div><div class="v" id="kvWritten">0</div></div>
      </div>
      <div class="row">
        <label>键数</label><input id="kvKeys" type="number" style="width:82px" value="20000" min="100" max="200000">
        <button class="small" id="kvRun">跑 KV</button>
      </div>
      <div class="err" id="kvErr"></div>
      <div class="tbl-wrap" style="max-height:170px">
        <table><thead><tr><th>阶段</th><th>SST 段</th><th>compaction</th><th>flush</th><th>WAL</th><th>耗时</th></tr></thead>
        <tbody id="kvStages"><tr><td colspan="6" class="pill idle">等待运行</td></tr></tbody></table>
      </div>
      <div class="note" id="kvNote">等待运行…</div>
    </div>

    <!-- 6. 公网 + 汇总 -->
    <div class="card">
      <h2>⑥ 公网只读探针 <span class="badge" id="pubState">idle</span></h2>
      <div class="hint">真实 <code>net::DialTCP</code> 连 8.148.80.173:30001；随后发送真实 TLS ClientHello 并读 ServerHello 记录头，证明该端口在讲 TLS（不做 https GET）。</div>
      <div class="src"><b>数据来源</b> net_bench.cpp:1164 RunPublicProbe · :356 TLS ClientHello · <b>基座</b> socket.hpp:499 net::DialTCP</div>
      <div class="metrics">
        <div class="metric"><div class="k">TCP 结果</div><div class="v" id="pubOk" style="font-size:15px">-</div></div>
        <div class="metric"><div class="k">TCP 延迟</div><div class="v accent" id="pubMs">-<small>ms</small></div></div>
        <div class="metric"><div class="k">TLS 记录</div><div class="v" id="pubTls" style="font-size:15px">-</div></div>
        <div class="metric"><div class="k">TLS 耗时</div><div class="v good" id="pubTlsMs">-<small>ms</small></div></div>
        <div class="metric"><div class="k">版本</div><div class="v" id="pubTlsVer" style="font-size:11.5px">-</div></div>
      </div>
      <div class="row">
        <button class="small" id="pubRun">探测公网</button>
        <button class="small ghost" id="pubClear">清空</button>
      </div>
      <div class="err" id="pubErr"></div>
      <div class="note" id="pubNote">未运行。</div>
      <div style="margin-top:10px;color:var(--muted);font-size:11px;letter-spacing:.6px">一键全跑汇总表</div>
      <div class="steps" id="steps"><div class="note">尚未运行。</div></div>
    </div>
  </section>

  <section class="grid big">
    <div class="panel">
      <h2>请求日志（最近 100 条，最新在前）</h2>
      <div class="tbl-wrap" style="max-height:300px">
        <table>
          <thead><tr><th>时间</th><th>阶段</th><th>状态</th><th>耗时 (ms)</th><th>尝试</th><th>结果</th><th>错误</th></tr></thead>
          <tbody id="logs"><tr><td colspan="7" class="pill idle">暂无请求。点「跑压测」或「一键全跑」。</td></tr></tbody>
        </table>
      </div>
      <div class="footer"><span id="updated">尚未刷新</span><span>API: <code>./api/state</code> <code>./api/logs</code> <code>./api/run-all</code></span></div>
    </div>
    <div class="panel">
      <h2>延迟分布（10ms 分桶）</h2>
      <canvas id="chart" width="720" height="300"></canvas>
      <div class="note" id="chartNote">等待压测数据…</div>
      <div class="tbl-wrap" style="max-height:210px">
        <table>
          <thead><tr><th>并发</th><th>模式</th><th>完成</th><th>P50</th><th>P99</th><th>吞吐</th></tr></thead>
          <tbody id="netTable"><tr><td colspan="6" class="pill idle">尚未运行</td></tr></tbody>
        </table>
      </div>
    </div>
  </section>
</main>
<script>
(function(){
  var $ = function(id){ return document.getElementById(id); };
  var lastHistogram = [];
  var lastGen = -1;

  function fmt(v, d){ return (v===null||v===undefined||!isFinite(v)) ? '-' : Number(v).toFixed(d===undefined?1:d); }
  function setText(id, text){ var el=$(id); if(el && el.textContent!==text) el.textContent=text; }
  function esc(s){ return String(s===null||s===undefined?'':s).replace(/[<>&"]/g,function(c){return {'<':'&lt;','>':'&gt;','&':'&amp;','"':'&quot;'}[c];}); }
  function bytes(n){ if(!n) return '0 B'; if(n<1024) return n+' B'; if(n<1048576) return (n/1024).toFixed(1)+' KiB'; return (n/1048576).toFixed(2)+' MiB'; }

  async function getJson(path){
    var r = await fetch(path, {cache:'no-store'});
    var text = await r.text();
    var data = null;
    try { data = JSON.parse(text); } catch(e) { throw new Error('non-JSON HTTP '+r.status); }
    if(!r.ok) throw new Error((data && data.error) || ('HTTP '+r.status));
    return data;
  }

  function drawHistogram(bins){
    var canvas = $('chart'); if(!canvas) return;
    var dpr = window.devicePixelRatio || 1;
    var cssW = canvas.clientWidth || 720, cssH = 200;
    canvas.width = Math.floor(cssW*dpr); canvas.height = Math.floor(cssH*dpr);
    var ctx = canvas.getContext('2d');
    ctx.setTransform(dpr,0,0,dpr,0,0);
    ctx.clearRect(0,0,cssW,cssH);
    ctx.strokeStyle='#1d2a3f'; ctx.lineWidth=1;
    for(var i=0;i<=4;i++){ var y=10+(cssH-34)*i/4; ctx.beginPath(); ctx.moveTo(34,y); ctx.lineTo(cssW-8,y); ctx.stroke(); }
    if(!bins || !bins.length){ ctx.fillStyle='#5d6d85'; ctx.font='12px sans-serif'; ctx.fillText('无数据',38,cssH/2); return; }
    var max = Math.max.apply(null, bins.map(function(b){return b.count||0;}));
    max = Math.max(1, max);
    var plotW = cssW-46, plotH = cssH-40, bw = plotW / bins.length;
    bins.forEach(function(b,i){
      var h = Math.max(1, (b.count||0)/max*plotH);
      var x = 34 + i*bw + 1.5, y = 10 + (plotH-h);
      var grad = ctx.createLinearGradient(0,y,0,y+h);
      grad.addColorStop(0,'#4cc2ff'); grad.addColorStop(1,'rgba(76,194,255,.18)');
      ctx.fillStyle = grad;
      ctx.fillRect(x,y,Math.max(2,bw-3),h);
    });
    ctx.fillStyle='#8b9bb4'; ctx.font='10px ui-monospace,monospace';
    ctx.fillText(String(max), 4, 16); ctx.fillText('0', 18, 10+plotH);
    var step = Math.ceil(bins.length/6);
    bins.forEach(function(b,i){ if(i%step===0){ ctx.fillText((b.bucket_ms||0)+'ms', 34+i*bw, cssH-12); } });
  }

  function renderLogs(logs){
    var body = $('logs');
    if(!logs || !logs.length){ body.innerHTML='<tr><td colspan="7" class="pill idle">暂无请求。点「跑压测」或「一键全跑」。</td></tr>'; return; }
    body.innerHTML = logs.map(function(l){
      var status = l.status>0 ? l.status : 'ERR';
      var cls = l.ok ? 'ok' : 'fail';
      return '<tr><td>'+esc(l.at)+'</td><td>'+esc(l.phase)+'</td><td>'+status+'</td><td>'+fmt(l.ms,2)+
             '</td><td>'+(l.attempts||1)+'</td><td><span class="pill '+cls+'">'+(l.ok?'OK':'FAIL')+
             '</span></td><td style="color:#8b9bb4">'+esc(l.error)+'</td></tr>';
    }).join('');
  }

  function seriesFields(prefix, s){
    $(prefix+'P50').innerHTML = fmt(s.p50_ms,2)+'<small>ms</small>';
    $(prefix+'P99').innerHTML = fmt(s.p99_ms,2)+'<small>ms</small>';
    if($(prefix+'Tp')) $(prefix+'Tp').innerHTML = fmt(s.throughput,1)+'<small>req/s</small>';
  }

  function renderNet(s){
    var net = s.net || {};
    var cells = net.cells || [];
    var active = (net.active_index>=0 && cells[net.active_index]) ? cells[net.active_index] : null;
    var view = active || (cells.length ? cells[cells.length-1] : null);
    if(view){
      var st = view.stats || {};
      $('netDone').innerHTML = (st.done||0)+'<small>/'+(st.total||0)+'</small>';
      setText('netOk', String(st.ok||0)); setText('netFail', String(st.fail||0));
      seriesFields('net', st);
      lastHistogram = st.histogram || [];
      drawHistogram(lastHistogram);
      setText('netState', net.running ? ('running '+view.conc+'/'+view.mode) : (net.ran?'done':'idle'));
      $('netState').className = 'badge';
    } else {
      setText('netState', net.running?'running':'idle');
      drawHistogram([]);
    }
    setText('netErr', (view && view.stats && view.stats.last_error) ? ('最近错误：'+view.stats.last_error) : '');

    // 横条：每个 cell 的 P50，keep-alive 与 close 用不同颜色。
    var maxP = 0;
    cells.forEach(function(c){ maxP = Math.max(maxP, (c.stats && c.stats.p50_ms)||0); });
    maxP = Math.max(maxP, 0.001);
    var bars = cells.map(function(c){
      var st = c.stats || {};
      var w = Math.max(1, (st.p50_ms||0)/maxP*100);
      var cls = c.mode==='close' ? 'bar-fill close' : 'bar-fill';
      return '<div class="bar-row"><span>'+c.conc+' · '+esc(c.mode)+'</span><span class="bar-track"><i class="'+cls+'" style="width:'+w+'%"></i></span><span class="bar-val">'+fmt(st.p50_ms,2)+' ms</span></div>';
    }).join('');
    $('netBars').innerHTML = bars || '<div class="note">尚未运行。</div>';

    var rows = cells.map(function(c){
      var st = c.stats || {};
      return '<tr><td>'+c.conc+'</td><td>'+esc(c.mode)+'</td><td>'+(st.done||0)+'</td><td>'+fmt(st.p50_ms,2)+
             '</td><td>'+fmt(st.p99_ms,2)+'</td><td>'+fmt(st.throughput,1)+'</td></tr>';
    }).join('');
    $('netTable').innerHTML = rows || '<tr><td colspan="6" class="pill idle">尚未运行</td></tr>';
    var chartView = view && view.stats ? view.stats : {};
    $('chartNote').textContent = chartView.done ? ('样本 '+(chartView.done)+' 条 · '+view.conc+' 并发 · '+view.mode+' · P50 '+fmt(chartView.p50_ms,2)+' ms') : '等待压测数据…';
  }

  function renderH2(h){
    setText('h2State', h.ok ? 'done' : (h.skipped?'skipped':'idle'));
    $('h2Avg').innerHTML = fmt(h.h2 && h.h2.avg_ms,3)+'<small>ms</small>';
    $('h1Avg').innerHTML = fmt(h.h1 && h.h1.avg_ms,3)+'<small>ms</small>';
    $('h2P99').innerHTML = fmt(h.h2 && h.h2.p99_ms,3)+'<small>ms</small>';
    setText('h2Bytes', bytes(h.h2_bytes||0));
    setText('h2Ratio', (h.hpack_ratio? h.hpack_ratio.toFixed(2)+'x':'-'));
    setText('h2Reqs', String(h.requests||0));
    $('muxH1').innerHTML = h.mux_ok ? fmt(h.mux_h1_fast_avg_ms,3)+'<small>ms</small>' : '-';
    $('muxH2').innerHTML = h.mux_ok ? fmt(h.mux_h2_fast_avg_ms,3)+'<small>ms</small>' : '-';
    setText('muxSpeed', h.mux_speedup ? h.mux_speedup.toFixed(2)+'x' : '-');
    setText('h2Note', h.note || '等待运行…');
    setText('h2MuxNote', h.mux_note || '多路复用：等待运行…');
    setText('h2Err', h.error || '');
    if(h.error) $('h2State').className='badge dot off';
  }

  function renderIo(io){
    setText('ioState', io.ok ? 'done' : (io.skipped?'skipped':'idle'));
    setText('ioBackend', io.backend || '-');
    setText('ioWaits', String(io.waits||0));
    setText('ioReady', String(io.ready_events||0));
    setText('ioTimeouts', String(io.timeouts||0));
    $('ioP50').innerHTML = fmt((io.wake && io.wake.p50_ms ? io.wake.p50_ms*1000 : 0),1)+'<small>µs</small>';
    $('ioP99').innerHTML = fmt((io.wake && io.wake.p99_ms ? io.wake.p99_ms*1000 : 0),1)+'<small>µs</small>';
    setText('ioNote', io.note || '等待运行…');
    setText('ioErr', io.error || '');
    if(io.error) $('ioState').className='badge dot off';
  }

  function renderSqlite(sq){
    setText('sqlState', sq.ok ? 'done' : 'idle');
    $('sqlTx').innerHTML = fmt(sq.tx_ms,1)+'<small>ms</small>';
    $('sqlRow').innerHTML = fmt(sq.per_row_ms,1)+'<small>ms</small>';
    setText('sqlSpeed', sq.speedup? sq.speedup.toFixed(2)+'x':'-');
    setText('sqlWal', bytes(sq.wal_bytes||0));
    setText('sqlTotal', String(sq.total_rows||0));
    setText('sqlPages', (sq.page_count||0)+' × '+(sq.page_size||0)+' B');
    $('idxNone').innerHTML = sq.index_ok ? fmt(sq.index_none_p50_ms,3)+'<small>ms</small>' : '-';
    $('idxWith').innerHTML = sq.index_ok ? fmt(sq.index_with_p50_ms,3)+'<small>ms</small>' : '-';
    setText('idxSpeed', sq.index_speedup ? sq.index_speedup.toFixed(2)+'x' : '-');
    setText('explainNone', sq.explain_none || '-');
    setText('explainWith', sq.explain_with || '-');
    var note = '';
    if(sq.journal_mode) note = 'journal='+sq.journal_mode+' · synchronous='+(sq.synchronous||'?')+' · DB 文件 '+bytes(sq.db_bytes||0)+' · freelist='+(sq.freelist||0)+' · 索引构建 '+fmt(sq.index_build_ms,2)+' ms';
    setText('sqlNote', note || sq.error || '等待运行…');
    setText('sqlErr', sq.error || (sq.index_error || ''));
    if(sq.error) $('sqlState').className='badge dot off';
    var page = sq.page || [];
    if(page.length){
      $('sqlPage').innerHTML = page.map(function(r){
        return '<tr><td>'+esc(r[0])+'</td><td>'+esc(r[1])+'</td><td>'+esc(r[2])+'</td><td style="color:#8b9bb4">'+esc(r[3])+'</td><td>'+esc(r[4])+'</td></tr>';
      }).join('');
    } else if(sq.page_ok){
      $('sqlPage').innerHTML = '<tr><td colspan="5" class="pill idle">该页无数据（总数 '+(sq.page_total||0)+'）</td></tr>';
    }
  }

  function renderKv(kv){
    setText('kvState', kv.ok ? 'done' : 'idle');
    $('kvPut').innerHTML = fmt(kv.put_ms,1)+'<small>ms</small>';
    $('kvGet').innerHTML = fmt(kv.get_ms,1)+'<small>ms</small>';
    $('kvScan').innerHTML = fmt(kv.scan_ms,1)+'<small>ms</small>';
    $('kvFlush').innerHTML = fmt(kv.flush_ms,1)+'<small>ms</small>';
    $('kvExtra').innerHTML = fmt(kv.extra_put_ms,1)+'<small>ms</small>';
    setText('kvSst', String(kv.sstable_count||0));
    setText('kvComp', String(kv.compactions||0));
    setText('kvDir', bytes(kv.dir_bytes||0));
    setText('kvWritten', String(kv.written||0));
    var note = '';
    if(kv.written){
      note = '写入 '+(kv.written)+' 键 · 追加 '+(kv.written_extra||0)+' 键 · 命中 '+(kv.hits||0)+' / 未命中 '+(kv.misses||0)+
             ' · 遍历 '+(kv.scanned||0)+' 条 · WAL '+bytes(kv.wal_bytes||0)+' · MemTable '+bytes(kv.memtable_bytes||0)+
             ' · flush '+(kv.memtable_flushes||0)+' 次';
    }
    setText('kvNote', note || kv.error || '等待运行…');
    setText('kvErr', kv.error || '');
    if(kv.error) $('kvState').className='badge dot off';
    var stages = kv.stages || [];
    $('kvStages').innerHTML = stages.length ? stages.map(function(s){
      return '<tr><td><b>'+esc(s.name)+'</b></td><td>'+s.sstable_count+'</td><td>'+s.compactions+'</td><td>'+
             s.memtable_flushes+'</td><td>'+bytes(s.wal_bytes)+'</td><td>'+fmt(s.elapsed_ms,2)+' ms</td></tr>';
    }).join('') : '<tr><td colspan="6" class="pill idle">等待运行</td></tr>';
  }

  function renderPub(pub){
    setText('pubState', pub.ok ? 'done' : (pub.error ? 'failed' : 'idle'));
    setText('pubOk', pub.ok ? '可达' : (pub.error ? '失败' : '-'));
    $('pubOk').className = 'v ' + (pub.ok ? 'good' : (pub.error?'bad':''));
    $('pubMs').innerHTML = fmt(pub.connect_ms,2)+'<small>ms</small>';
    setText('pubTls', pub.tls_ok ? 'TLS OK' : (pub.tls_error ? 'TLS 失败' : '-'));
    $('pubTls').className = 'v ' + (pub.tls_ok ? 'good' : (pub.tls_error?'bad':''));
    $('pubTlsMs').innerHTML = pub.tls_ok ? fmt(pub.tls_ms,2)+'<small>ms</small>' : '-';
    setText('pubTlsVer', pub.tls_version || '-');
    setText('pubNote', pub.note || '未运行。');
    setText('pubErr', pub.error || '');
    if(pub.error) $('pubState').className='badge dot off';
  }

  function renderSteps(steps){
    var el = $('steps');
    if(!steps || !steps.length){ el.innerHTML='<div class="note">尚未运行。</div>'; return; }
    var rows = steps.map(function(s){
      return '<tr><td><b>'+esc(s.step)+'</b></td><td class="detail">'+esc(s.detail||'')+'</td><td>'+fmt(s.ms,0)+' ms</td>'+
             '<td><span class="pill '+(s.ok?'ok':'fail')+'">'+(s.ok?'OK':'FAIL')+'</span></td></tr>';
    }).join('');
    el.innerHTML = '<table class="summary"><thead><tr><th>卡片</th><th>关键数字</th><th>耗时</th><th>结果</th></tr></thead><tbody>'+rows+'</tbody></table>';
  }

  function renderState(s){
    setText('genBadge', '第 '+(s.generation||0)+' 轮');
    setText('stage', s.busy ? ('running · '+s.stage) : s.stage);
    $('dot').className = 'dot ' + (s.busy?'busy':'live');
    if(s.last_error){
      $('lastError').style.display='inline-flex';
      setText('lastError', s.last_error);
    } else { $('lastError').style.display='none'; }
    renderNet(s); renderH2(s.h2||{}); renderIo(s.io||{}); renderSqlite(s.sqlite||{}); renderKv(s.kv||{}); renderPub(s.pub||{}); renderSteps(s.steps||[]);
    lastGen = s.generation||0;
  }

  async function refresh(){
    try{
      var results = await Promise.all([getJson('./api/state'), getJson('./api/logs')]);
      renderState(results[0]);
      renderLogs(results[1].logs||[]);
      setText('updated', '最后刷新 '+new Date().toLocaleTimeString()+' · 500ms 轮询');
      $('dot').className = 'dot ' + (results[0].busy?'busy':'live');
    }catch(err){
      $('dot').className = 'dot off';
      setText('stage', 'offline');
      setText('updated', '无法连接 demo 服务：'+err.message);
    }
  }

  async function post(path, btn){
    if(btn && btn.disabled) return;
    if(btn){ btn.disabled=true; }
    try{
      var j = await getJson(path);
      if(!j.ok && j.error){ setText('lastError', j.error); $('lastError').style.display='inline-flex'; }
    }catch(err){
      setText('lastError', '启动失败：'+err.message); $('lastError').style.display='inline-flex';
    }
    setTimeout(function(){ if(btn) btn.disabled=false; refresh(); }, 500);
  }

  function netQuery(){
    var q = new URLSearchParams({
      url: $('netUrl').value.trim(),
      concs: $('netConcs').value.trim(),
      count: $('netCount').value,
      timeout: $('netTimeout').value,
      retry: $('netRetry').value
    });
    return q.toString();
  }

  $('runAll').addEventListener('click', function(){ post('./api/run-all?'+netQuery(), this); });
  $('reset').addEventListener('click', function(){ post('./api/reset', this); });
  $('netRun').addEventListener('click', function(){ post('./api/net/run?'+netQuery(), this); });
  $('h2Run').addEventListener('click', function(){
    var q = new URLSearchParams({
      count: $('h2Count').value,
      streams: $('h2Streams').value,
      body: $('h2Body').value,
      slow: $('h2Slow').value
    });
    post('./api/h2/run?'+q.toString(), this);
  });
  $('ioRun').addEventListener('click', function(){ post('./api/io/run?rounds='+encodeURIComponent($('ioRounds').value), this); });
  $('sqlRun').addEventListener('click', function(){ post('./api/sqlite/run?rows='+encodeURIComponent($('sqlRows').value), this); });
  $('sqlPageRun').addEventListener('click', function(){ post('./api/sqlite/page?offset=0&limit=20', this); });
  $('kvRun').addEventListener('click', function(){ post('./api/kv/run?keys='+encodeURIComponent($('kvKeys').value), this); });
  $('pubRun').addEventListener('click', function(){ post('./api/pub/run', this); });
  $('pubClear').addEventListener('click', function(){ post('./api/pub/clear', this); });

  window.addEventListener('resize', function(){ drawHistogram(lastHistogram); });
  drawHistogram([]);
  refresh();
  setInterval(refresh, 500);
})();
</script>
</body>
</html>
)HTML";

}  // namespace demo06
