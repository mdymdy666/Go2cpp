/**
 * @file web_ui.hpp
 * @brief demo02 的 Web UI：单文件内联 HTML/CSS/JS（暗色、无外部依赖）。
 *
 * ## 设计约束（与任务书一致）
 * 1. **暗色**：背景 #0b0f14，面板 #111820，强调色 #4dd4ac；
 * 2. **数字/表格/历史**：GMP 摘要用等宽数字，调用历史是真正的表格；
 * 3. **500ms 自刷新**：`setInterval(refresh, 500)`，只拉 `/api/gmp` 与
 *    `/api/history`，不整页刷新；
 * 4. **不白屏**：HTML 里先写死骨架与占位值，JS 失败也只影响动态区；
 * 5. **相对路径**：所有请求都用 `./api/...`，在 `/demo/02/` 反代下同样工作。
 *
 * ## 为什么不用前端框架
 * demo 的可执行文件是单个 C++ 二进制，UI 由 `http_server.cpp` 原样返回；
 * 引入 node_modules 会让「纯 C++ 演示链路」多一个构建依赖。
 */

#pragma once

#include <string_view>

namespace demo02 {

/// 首屏 HTML（约 600 行；CSS/JS 全部内联）。
inline constexpr std::string_view kIndexHtml = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<link rel="icon" href="data:,">
<title>Go2Cpp demo02 · MCP 监控台</title>
<style>
  :root {
    --bg: #0b0f14;
    --panel: #111820;
    --panel-2: #0e141b;
    --border: #1f2a37;
    --text: #d7e2ee;
    --muted: #7d8ea3;
    --accent: #4dd4ac;
    --accent-2: #58a6ff;
    --warn: #f5c451;
    --err: #ff6b6b;
    --ok: #4dd4ac;
    --mono: ui-monospace, SFMono-Regular, Menlo, Consolas, "Liberation Mono", monospace;
  }
  * { box-sizing: border-box; }
  html, body { margin: 0; padding: 0; background: var(--bg); color: var(--text); }
  body {
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", "PingFang SC",
                 "Microsoft YaHei", sans-serif;
    font-size: 14px;
    line-height: 1.5;
    min-height: 100vh;
  }
  .mono { font-family: var(--mono); font-variant-numeric: tabular-nums; }
  header {
    display: flex; flex-wrap: wrap; align-items: center; gap: 12px;
    padding: 14px 20px; border-bottom: 1px solid var(--border);
    background: linear-gradient(180deg, #101822, #0b0f14);
    position: sticky; top: 0; z-index: 5;
  }
  header h1 { font-size: 17px; margin: 0; letter-spacing: .2px; }
  header h1 span { color: var(--accent); }
  .badge {
    display: inline-flex; align-items: center; gap: 6px;
    border: 1px solid var(--border); border-radius: 999px;
    padding: 2px 10px; font-size: 12px; color: var(--muted);
    background: var(--panel-2);
  }
  .dot { width: 8px; height: 8px; border-radius: 50%; background: var(--muted); }
  .dot.ok { background: var(--ok); box-shadow: 0 0 8px rgba(77,212,172,.7); }
  .dot.err { background: var(--err); box-shadow: 0 0 8px rgba(255,107,107,.7); }
  .dot.warn { background: var(--warn); }
  main { padding: 18px 20px 40px; max-width: 1380px; margin: 0 auto; }
  .grid { display: grid; gap: 14px; grid-template-columns: minmax(300px, 380px) 1fr; }
  @media (max-width: 980px) { .grid { grid-template-columns: 1fr; } }
  .panel {
    background: var(--panel); border: 1px solid var(--border);
    border-radius: 10px; padding: 14px 16px;
  }
  .panel h2 {
    font-size: 13px; margin: 0 0 10px; color: var(--muted);
    text-transform: uppercase; letter-spacing: .08em; font-weight: 600;
  }
  .row { display: flex; gap: 8px; flex-wrap: wrap; align-items: center; }
  label.field { display: block; font-size: 12px; color: var(--muted); margin: 8px 0 4px; }
  input[type=text], input[type=password], select, textarea {
    width: 100%; background: var(--panel-2); color: var(--text);
    border: 1px solid var(--border); border-radius: 7px;
    padding: 8px 10px; font-family: var(--mono); font-size: 13px;
    outline: none;
  }
  input:focus, select:focus, textarea:focus { border-color: var(--accent-2); }
  button {
    background: #16212e; color: var(--text); border: 1px solid var(--border);
    border-radius: 7px; padding: 7px 12px; cursor: pointer;
    font-size: 13px; font-family: inherit;
  }
  button:hover { border-color: var(--accent-2); color: #fff; }
  button.primary { background: rgba(77,212,172,.12); border-color: rgba(77,212,172,.45); color: var(--accent); }
  button.danger { background: rgba(255,107,107,.1); border-color: rgba(255,107,107,.4); color: var(--err); }
  button:disabled { opacity: .5; cursor: not-allowed; }
  .hint { color: var(--muted); font-size: 12px; }
  .err-text { color: var(--err); font-size: 12px; font-family: var(--mono); word-break: break-all; }
  .ok-text { color: var(--ok); }
  .kv { display: grid; grid-template-columns: 150px 1fr; gap: 4px 10px; font-size: 13px; }
  .kv .k { color: var(--muted); }
  .kv .v { font-family: var(--mono); font-variant-numeric: tabular-nums; }
  .cards { display: grid; gap: 12px; grid-template-columns: repeat(auto-fill, minmax(240px, 1fr)); }
  .card {
    background: var(--panel-2); border: 1px solid var(--border);
    border-radius: 9px; padding: 12px; display: flex; flex-direction: column; gap: 8px;
  }
  .card h3 { margin: 0; font-size: 14px; color: var(--accent-2); font-family: var(--mono); }
  .card p { margin: 0; color: var(--muted); font-size: 12px; min-height: 32px; }
  .card .result {
    font-family: var(--mono); font-size: 11px; color: var(--text);
    background: #0a0f15; border: 1px solid var(--border); border-radius: 6px;
    padding: 6px 8px; max-height: 110px; overflow: auto; white-space: pre-wrap;
    word-break: break-all;
  }
  .gmp-stats { display: grid; grid-template-columns: repeat(auto-fill, minmax(110px, 1fr)); gap: 8px; }
  .stat {
    background: var(--panel-2); border: 1px solid var(--border);
    border-radius: 8px; padding: 8px 10px;
  }
  .stat .label { color: var(--muted); font-size: 11px; }
  .stat .value {
    font-family: var(--mono); font-size: 20px; font-variant-numeric: tabular-nums;
    color: var(--accent); line-height: 1.2;
  }
  .stat .value.err { color: var(--err); font-size: 13px; }
  table { width: 100%; border-collapse: collapse; font-size: 12px; }
  th, td { text-align: left; padding: 6px 8px; border-bottom: 1px solid var(--border); vertical-align: top; }
  th { color: var(--muted); font-weight: 600; font-size: 11px; text-transform: uppercase; letter-spacing: .05em; }
  td.num { font-family: var(--mono); font-variant-numeric: tabular-nums; text-align: right; }
  .tag { display: inline-block; padding: 1px 7px; border-radius: 999px; font-size: 11px; font-family: var(--mono); }
  .tag.ok { color: var(--ok); background: rgba(77,212,172,.1); border: 1px solid rgba(77,212,172,.35); }
  .tag.err { color: var(--err); background: rgba(255,107,107,.1); border: 1px solid rgba(255,107,107,.35); }
  .tag.warn { color: var(--warn); background: rgba(245,196,81,.1); border: 1px solid rgba(245,196,81,.35); }
  .tag.muted { color: var(--muted); background: var(--panel-2); border: 1px solid var(--border); }
  .scroll { max-height: 320px; overflow: auto; }
  .logs { font-family: var(--mono); font-size: 11px; color: var(--muted); white-space: pre-wrap; }
  .footer { color: var(--muted); font-size: 12px; margin-top: 18px; }
  .toast {
    position: fixed; right: 18px; bottom: 18px; max-width: 520px;
    background: #131c26; border: 1px solid var(--border); border-left: 3px solid var(--err);
    border-radius: 8px; padding: 10px 14px; font-family: var(--mono); font-size: 12px;
    white-space: pre-wrap; z-index: 20; display: none;
  }
  .toast.show { display: block; }
  a { color: var(--accent-2); }
</style>
</head>
<body>
<header>
  <h1>Go2Cpp <span>demo02</span> · MCP 监控台</h1>
  <span class="badge"><span class="dot ok" id="dot-service"></span>服务 <b class="mono" id="svc-port">30302</b></span>
  <span class="badge"><span class="dot" id="dot-gmp"></span>GMP 30201 <b class="mono" id="gmp-state">检测中</b></span>
  <span class="badge">协议 <b class="mono" id="protocol">2025-06-18</b></span>
  <span class="badge">key 指纹 <b class="mono" id="key-fp">未连接</b></span>
  <span class="badge">工具 <b class="mono" id="tool-count">5</b></span>
</header>

<main>
  <div class="grid">
    <section class="panel">
      <h2>① API-key 连接</h2>
      <label class="field" for="key">MCP_API_KEY（掩码输入，不写入日志）</label>
      <div class="row">
        <input id="key" type="password" placeholder="export MCP_API_KEY=... 的同一个值" autocomplete="off">
        <button id="eye" title="显示/隐藏">显示</button>
      </div>
      <div class="row" style="margin-top:10px">
        <button class="primary" id="btn-connect">连接</button>
        <button id="btn-tools">列工具</button>
        <button id="btn-clear">清空历史</button>
      </div>
      <div id="connect-msg" class="hint" style="margin-top:8px">尚未连接。key 只保存在本标签页 sessionStorage。</div>

      <h2 style="margin-top:18px">② 错误演示</h2>
      <div class="row">
        <button class="danger" id="btn-badkey">错误 key → -32001</button>
        <button class="danger" id="btn-badkey-http">错 key 直连 HTTP → 401 / -32001</button>
        <button class="danger" id="btn-unknown">未知工具 → -32001</button>
        <button class="danger" id="btn-whitelist">白名单拒绝 → -32602</button>
      </div>
      <div id="demo-msg" class="hint" style="margin-top:8px">点按钮会真实走协议层，结果显示在下方历史表；HTTP 按钮额外显示状态码与响应原文。</div>

      <h2 style="margin-top:18px">③ 服务状态</h2>
      <div class="kv">
        <div class="k">demo</div><div class="v" id="st-demo">-</div>
        <div class="k">version</div><div class="v" id="st-version">-</div>
        <div class="k">uptime</div><div class="v" id="st-uptime">-</div>
        <div class="k">调用（总/失败）</div><div class="v" id="st-calls">0 / 0</div>
        <div class="k">平均耗时</div><div class="v" id="st-avg">0 ms</div>
        <div class="k">GMP base</div><div class="v" id="st-gmpbase">http://127.0.0.1:30201</div>
      </div>
    </section>

    <section class="panel">
      <h2>实时 GMP 摘要（500ms 自刷新）</h2>
      <div id="gmp-error" class="err-text" style="display:none"></div>
      <div class="gmp-stats" id="gmp-stats">
        <div class="stat"><div class="label">P（处理器）</div><div class="value" id="gmp-p">-</div></div>
        <div class="stat"><div class="label">M（worker）</div><div class="value" id="gmp-m">-</div></div>
        <div class="stat"><div class="label">running</div><div class="value" id="gmp-running">-</div></div>
        <div class="stat"><div class="label">runnable G</div><div class="value" id="gmp-runnable">-</div></div>
        <div class="stat"><div class="label">tasks（G）</div><div class="value" id="gmp-tasks">-</div></div>
        <div class="stat"><div class="label">machines</div><div class="value" id="gmp-machines">-</div></div>
        <div class="stat"><div class="label">sync waiters</div><div class="value" id="gmp-waiters">-</div></div>
        <div class="stat"><div class="label">RSS</div><div class="value" id="gmp-rss">-</div></div>
        <div class="stat"><div class="label">threads</div><div class="value" id="gmp-threads">-</div></div>
        <div class="stat"><div class="label">事件 totals</div><div class="value" id="gmp-events">-</div></div>
        <div class="stat"><div class="label">runqueue local/global</div><div class="value" id="gmp-runqueue">-</div></div>
      </div>
      <div class="hint" style="margin-top:10px">
        数据来自 <code>127.0.0.1:30201/debug/*</code>（只读）。30201 没起时这里显示错误，<b>不会</b>伪造数据。
      </div>
      <div id="gmp-raw" class="logs scroll" style="margin-top:8px; max-height: 140px;"></div>
    </section>
  </div>

  <section class="panel" style="margin-top:14px">
    <h2>工具卡片（点击按钮 = 真实 tools/call）</h2>
    <div class="cards" id="cards">
      <div class="card">
        <h3>gmp_status</h3>
        <p>GET 30201 的五个只读 debug 端点；30201 没起返回结构化错误。</p>
        <label class="field">endpoint</label>
        <select id="arg-gmp-endpoint">
          <option value="">全部（5 个端点）</option>
          <option value="/debug/scheduler">/debug/scheduler</option>
          <option value="/debug/events">/debug/events</option>
          <option value="/debug/sync">/debug/sync</option>
          <option value="/debug/resources">/debug/resources</option>
          <option value="/debug/fibers">/debug/fibers</option>
        </select>
        <button class="primary" data-tool="gmp_status">调用 gmp_status</button>
        <div class="result" id="res-gmp_status">（未调用）</div>
      </div>
      <div class="card">
        <h3>run_command</h3>
        <p>白名单前缀（curl/ls/cat/ss/pgrep/head/tail），拒绝 shell 元字符。</p>
        <label class="field">command</label>
        <input id="arg-run-command" type="text" value="ls demo" spellcheck="false">
        <button class="primary" data-tool="run_command">调用 run_command</button>
        <div class="result" id="res-run_command">（未调用）</div>
      </div>
      <div class="card">
        <h3>system_info</h3>
        <p>读 /proc/self：pid、线程、RSS、CPU 时间、ulimit。</p>
        <button class="primary" data-tool="system_info">调用 system_info</button>
        <div class="result" id="res-system_info">（未调用）</div>
      </div>
      <div class="card">
        <h3>file_read</h3>
        <p>只允许 docs/demos/**，realpath 校验防穿越。</p>
        <label class="field">path</label>
        <input id="arg-file-read" type="text" value="docs/demos/mcp-gmp.md" spellcheck="false">
        <button class="primary" data-tool="file_read">调用 file_read</button>
        <div class="result" id="res-file_read">（未调用）</div>
      </div>
      <div class="card">
        <h3>http_get</h3>
        <p>只读任意 http:// URL，超时 5s、正文 64 KiB 上限。</p>
        <label class="field">url</label>
        <input id="arg-http-get" type="text" value="http://127.0.0.1:30201/debug/scheduler" spellcheck="false">
        <button class="primary" data-tool="http_get">调用 http_get</button>
        <div class="result" id="res-http_get">（未调用）</div>
      </div>
    </div>
  </section>

  <section class="panel" style="margin-top:14px">
    <h2>调用历史（最近 200 条，实时；分页 20 条/页）</h2>
    <div class="row" style="margin-bottom:8px">
      <select id="hist-filter" style="width:auto" title="按类型筛选">
        <option value="all">全部</option>
        <option value="tools">仅工具调用</option>
        <option value="errors">仅错误</option>
      </select>
      <span class="hint" id="hist-agg">工具聚合：暂无</span>
      <span style="flex:1"></span>
      <button id="hist-prev">上一页</button>
      <span class="hint mono" id="hist-page">1 / 1（0 条）</span>
      <button id="hist-next">下一页</button>
    </div>
    <div class="scroll" style="max-height: 360px">
      <table>
        <thead>
          <tr>
            <th>#</th><th>时间</th><th>来源</th><th>类型</th><th>工具</th>
            <th>参数</th><th class="num">耗时</th><th>结果</th><th>摘要 / 错误</th>
          </tr>
        </thead>
        <tbody id="history-body">
          <tr><td colspan="9" class="hint">（暂无调用；连接后点工具卡片）</td></tr>
        </tbody>
      </table>
    </div>
  </section>

  <section class="panel" style="margin-top:14px">
    <h2>审计日志（stderr 同款，key 已脱敏）</h2>
    <div id="audit-log" class="logs scroll" style="max-height: 220px">（暂无日志）</div>
  </section>

  <div class="footer">
    demo/02-mcp-monitor · 端口 <b class="mono">30302</b> · 纯 C++（mcp_core + go2cpp network）·
    请求全部走相对路径 <code>./api/...</code>，可被 <code>/demo/02/</code> 反向代理。
  </div>
</main>

<div class="toast" id="toast"></div>

<script>
(function () {
  "use strict";

  // 相对路径：页面在 / 或 /demo/02/ 下都能正确解析到 ./api/...
  const API = {
    status: "./api/status",
    connect: "./api/connect",
    tools: "./api/tools",
    call: "./api/call",
    history: "./api/history",
    gmp: "./api/gmp",
    errordemo: "./api/error-demo",
    logs: "./api/logs",
    reset: "./api/reset"
  };

  const state = {
    key: sessionStorage.getItem("demo02_key") || "",
    connected: false,
    history: [],
    historyPage: 0,
    historyFilter: "all",
    lastError: ""
  };

  const $ = (id) => document.getElementById(id);
  const esc = (value) => String(value === undefined || value === null ? "" : value)
    .replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
  const fmtMs = (value) => (value === undefined || value === null) ? "-" : (Math.round(value * 10) / 10) + " ms";
  const fmtNum = (value) => (value === undefined || value === null) ? "-" : String(value);

  function toast(message, bad) {
    const el = $("toast");
    el.textContent = message;
    el.style.borderLeftColor = bad ? "var(--err)" : "var(--ok)";
    el.classList.add("show");
    clearTimeout(toast._timer);
    toast._timer = setTimeout(function () { el.classList.remove("show"); }, 5200);
  }

  async function request(url, options) {
    const opts = Object.assign({ method: "GET", headers: {} }, options || {});
    opts.headers = Object.assign({}, opts.headers);
    if (state.key) {
      opts.headers["X-MCP-Key"] = state.key;
    }
    if (opts.body) {
      opts.headers["Content-Type"] = "application/json";
    }
    const response = await fetch(url, opts);
    const text = await response.text();
    let data = null;
    try {
      data = text ? JSON.parse(text) : {};
    } catch (error) {
      data = { ok: false, error: { code: -32700, message: "响应不是 JSON: " + text.slice(0, 200) } };
    }
    data.__http_status = response.status;
    return data;
  }

  function setDot(id, cls) {
    const el = $(id);
    el.className = "dot " + cls;
  }

  function renderStatus(status) {
    if (!status || !status.ok) { return; }
    $("svc-port").textContent = status.port || "30302";
    $("protocol").textContent = status.protocol_version || "2025-06-18";
    $("tool-count").textContent = status.tools || 0;
    $("st-demo").textContent = status.demo || "-";
    $("st-version").textContent = status.version || "-";
    $("st-uptime").textContent = ((status.uptime_ms || 0) / 1000).toFixed(1) + " s";
    $("st-calls").textContent = (status.calls ? status.calls.total : 0) + " / " +
      (status.calls ? status.calls.failed : 0);
    $("st-avg").textContent = fmtMs(status.calls ? status.calls.avg_ms : 0);
    $("st-gmpbase").textContent = status.gmp_base || "http://127.0.0.1:30201";
    if (status.auth && status.auth.fingerprint) {
      $("key-fp").textContent = status.auth.fingerprint;
    }
  }

  function renderGmp(gmp) {
    const summary = (gmp && gmp.summary) || {};
    const available = !!(summary.available);
    setDot("dot-gmp", available ? "ok" : "err");
    $("gmp-state").textContent = available ? "在线" : "离线";
    $("gmp-error").style.display = available ? "none" : "block";
    if (!available) {
      $("gmp-error").textContent = "30201 不可用：" + (summary.error || "连接失败");
    }
    $("gmp-p").textContent = fmtNum(summary.p);
    $("gmp-m").textContent = fmtNum(summary.m);
    $("gmp-running").textContent = summary.running === true ? "true" : (summary.running === false ? "false" : "-");
    $("gmp-runnable").textContent = fmtNum(summary.runnable_total);
    $("gmp-tasks").textContent = fmtNum(summary.tasks);
    $("gmp-machines").textContent = fmtNum(summary.machines);
    $("gmp-waiters").textContent = fmtNum(summary.sync_waiters);
    $("gmp-rss").textContent = summary.rss_kib ? (summary.rss_kib / 1024).toFixed(1) + " MiB" : "-";
    $("gmp-threads").textContent = fmtNum(summary.threads);
    const runqueue = summary.runqueue || {};
    $("gmp-runqueue").textContent = summary.runqueue
      ? fmtNum(runqueue.local_total) + " / " + fmtNum(runqueue.global)
      : "-";
    let events = "-";
    if (summary.events_totals && typeof summary.events_totals === "object") {
      const parts = [];
      Object.keys(summary.events_totals).slice(0, 3).forEach(function (name) {
        parts.push(name + "=" + summary.events_totals[name]);
      });
      events = parts.join(" ") || "-";
    }
    $("gmp-events").textContent = events;
    $("gmp-raw").textContent = JSON.stringify(gmp.endpoints ? Object.keys(gmp.endpoints) : {}, null, 0).slice(0, 400);
  }

  const HISTORY_PAGE_SIZE = 20;

  function renderHistory(history) {
    const entries = (history && history.entries) || [];
    state.history = entries;
    const body = $("history-body");

    // 工具聚合：次数 / 失败 / 累计耗时。数据来自服务端真实 elapsed_ms，
    // 不是前端计时；agent 走 stdio 的调用同样计入。
    const agg = {};
    entries.forEach(function (entry) {
      if (entry.kind !== "tool_call") { return; }
      const name = entry.tool || "?";
      if (!agg[name]) { agg[name] = { count: 0, failed: 0, ms: 0 }; }
      agg[name].count += 1;
      agg[name].ms += Number(entry.elapsed_ms || 0);
      if (!entry.ok) { agg[name].failed += 1; }
    });
    const aggParts = Object.keys(agg).map(function (name) {
      const item = agg[name];
      return name + " " + item.count + " 次/" + Math.round(item.ms) + "ms" +
        (item.failed ? "（失败 " + item.failed + "）" : "");
    });
    $("hist-agg").textContent = aggParts.length
      ? "工具聚合：" + aggParts.join(" · ")
      : "工具聚合：暂无";

    const filter = state.historyFilter;
    const filtered = entries.slice().reverse().filter(function (entry) {
      if (filter === "tools") { return entry.kind === "tool_call"; }
      if (filter === "errors") { return entry.ok === false; }
      return true;
    });
    const pages = Math.max(1, Math.ceil(filtered.length / HISTORY_PAGE_SIZE));
    if (state.historyPage >= pages) { state.historyPage = pages - 1; }
    if (state.historyPage < 0) { state.historyPage = 0; }
    const start = state.historyPage * HISTORY_PAGE_SIZE;
    const rows = filtered.slice(start, start + HISTORY_PAGE_SIZE).map(function (entry) {
      const status = entry.ok
        ? '<span class="tag ok">ok</span>'
        : '<span class="tag err">err' + (entry.rpc_code ? " " + entry.rpc_code : '') + '</span>';
      const source = '<span class="tag muted">' + esc(entry.source) + '</span>';
      const kind = '<span class="tag muted">' + esc(entry.kind) + '</span>';
      return "<tr>" +
        '<td class="num">' + esc(entry.id) + "</td>" +
        '<td class="num">' + esc(entry.time) + "</td>" +
        "<td>" + source + "</td>" +
        "<td>" + kind + "</td>" +
        '<td class="mono">' + esc(entry.tool) + "</td>" +
        '<td class="mono" style="max-width:260px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap">' + esc(entry.arguments) + "</td>" +
        '<td class="num">' + fmtMs(entry.elapsed_ms) + "</td>" +
        "<td>" + status + "</td>" +
        '<td class="mono" style="max-width:360px;word-break:break-all">' + esc(entry.error || entry.preview) + "</td>" +
        "</tr>";
    });
    $("hist-page").textContent = (state.historyPage + 1) + " / " + pages +
      "（" + filtered.length + " 条）";
    $("hist-prev").disabled = state.historyPage <= 0;
    $("hist-next").disabled = state.historyPage >= pages - 1;
    body.innerHTML = rows.length
      ? rows.join("")
      : '<tr><td colspan="9" class="hint">（暂无调用；连接后点工具卡片）</td></tr>';
  }

  function renderLogs(logs) {
    const entries = (logs && logs.entries) || [];
    if (!entries.length) {
      $("audit-log").textContent = "（暂无日志）";
      return;
    }
    $("audit-log").textContent = entries.map(function (entry) { return entry.line; }).join("\n");
  }

  async function refreshStatus() {
    try {
      const status = await request(API.status);
      setDot("dot-service", status.ok ? "ok" : "err");
      renderStatus(status);
    } catch (error) {
      setDot("dot-service", "err");
    }
  }

  async function refreshGmp() {
    if (!state.connected) {
      return;
    }
    try {
      const gmp = await request(API.gmp);
      renderGmp(gmp);
    } catch (error) {
      // 忽略单次轮询失败，下一轮再试（不白屏）。
    }
  }

  async function refreshHistory() {
    if (!state.connected) {
      return;
    }
    try {
      const history = await request(API.history + "?limit=200");
      renderHistory(history);
    } catch (error) {
      // 忽略
    }
  }

  async function refreshLogs() {
    if (!state.connected) {
      return;
    }
    try {
      const logs = await request(API.logs + "?limit=120");
      renderLogs(logs);
    } catch (error) {
      // 忽略
    }
  }

  async function connect() {
    const key = $("key").value.trim();
    if (!key) {
      $("connect-msg").innerHTML = '<span class="err-text">请输入 API-key（与 server 的 MCP_API_KEY 一致）</span>';
      return;
    }
    state.key = key;
    sessionStorage.setItem("demo02_key", key);
    $("connect-msg").textContent = "校验中…";
    try {
      const data = await request(API.connect, {
        method: "POST",
        body: JSON.stringify({ apiKey: key })
      });
      if (data.ok) {
        state.connected = true;
        $("key-fp").textContent = data.key_fingerprint || "-";
        $("connect-msg").innerHTML = '<span class="ok-text">已连接：protocol ' +
          esc(data.protocol_version) + "，key 指纹 " + esc(data.key_fingerprint) + "</span>";
        toast("连接成功：" + (data.protocol_version || ""));
        refreshStatus();
        refreshTools();
      } else {
        state.connected = false;
        const err = (data.error || {});
        $("connect-msg").innerHTML = '<span class="err-text">连接失败：' +
          esc(err.code || data.__http_status) + " " + esc(err.message || "unknown") + "</span>";
        toast("连接失败：" + (err.message || ""), true);
      }
    } catch (error) {
      $("connect-msg").innerHTML = '<span class="err-text">连接异常：' + esc(error.message) + "</span>";
    }
  }

  async function refreshTools() {
    try {
      const data = await request(API.tools);
      if (data.tools) {
        $("tool-count").textContent = data.tools.length;
        data.tools.forEach(function (tool) {
          const card = document.querySelector('[data-tool="' + tool.name + '"]');
          if (card && tool.description) {
            const p = card.parentElement.querySelector("p");
            if (p) { p.textContent = tool.description; }
          }
        });
      }
    } catch (error) { /* 忽略 */ }
  }

  function collectArgs(tool) {
    if (tool === "gmp_status") {
      const endpoint = $("arg-gmp-endpoint").value;
      return endpoint ? { endpoint: endpoint } : {};
    }
    if (tool === "run_command") {
      return { command: $("arg-run-command").value };
    }
    if (tool === "file_read") {
      return { path: $("arg-file-read").value };
    }
    if (tool === "http_get") {
      return { url: $("arg-http-get").value };
    }
    return {};
  }

  async function callTool(tool) {
    if (!state.connected) {
      toast("请先连接（输入 API-key 并点连接）", true);
      $("key").focus();
      return;
    }
    const target = $("res-" + tool);
    if (target) { target.textContent = "调用中…"; }
    try {
      const data = await request(API.call, {
        method: "POST",
        body: JSON.stringify({ tool: tool, arguments: collectArgs(tool) })
      });
      const rpc = data.rpc || {};
      const result = rpc.result || {};
      const text = (result.content && result.content[0] && result.content[0].text) || "";
      const isError = result.isError === true || !data.ok;
      if (target) {
        target.textContent = text || JSON.stringify(rpc.error || data.error || {}, null, 2);
        target.style.color = isError ? "var(--err)" : "var(--text)";
      }
      if (isError) {
        toast(tool + " 返回错误：" + (text || JSON.stringify(rpc.error || data.error || {})), true);
      }
      refreshHistory();
      refreshLogs();
    } catch (error) {
      if (target) { target.textContent = "请求失败：" + error.message; }
      toast("请求失败：" + error.message, true);
    }
  }

  async function errorDemo(mode) {
    try {
      const data = await request(API.errordemo + "?mode=" + encodeURIComponent(mode), { method: "POST" });
      const err = data.error || {};
      const message = "code=" + (err.code || "?") + " message=" + (err.message || "?");
      $("demo-msg").innerHTML = '<span class="err-text">' + esc(message) + "</span>";
      toast(mode + " → " + message, true);
      refreshHistory();
      refreshLogs();
    } catch (error) {
      toast("错误演示失败：" + error.message, true);
    }
  }

  async function errorHttpDemo() {
    // 故意不带 X-MCP-Key：用错误 body key 直连 /api/connect，复现
    // 真实 HTTP 401 + {"code":-32001,...} 原文（不经过正确 key 的 header）。
    try {
      const response = await fetch(API.connect, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ apiKey: "demo02-wrong-key" })
      });
      const text = await response.text();
      let data = {};
      try { data = JSON.parse(text); } catch (error) { data = {}; }
      const err = data.error || {};
      $("demo-msg").innerHTML = '<span class="err-text">HTTP ' + response.status +
        " · code=" + esc(err.code) + " · " + esc(text.slice(0, 240)) + "</span>";
      toast("HTTP " + response.status + " / -32001：错误 key 被拒", true);
      refreshHistory();
      refreshLogs();
    } catch (error) {
      toast("HTTP 演示失败：" + error.message, true);
    }
  }

  async function clearHistory() {
    try {
      await request(API.reset, { method: "POST" });
      state.historyPage = 0;
      toast("历史已清空");
      refreshHistory();
      refreshLogs();
    } catch (error) {
      toast("清空失败：" + error.message, true);
    }
  }

  // ---- 事件绑定 ----
  $("btn-connect").addEventListener("click", connect);
  $("key").addEventListener("keydown", function (event) {
    if (event.key === "Enter") { connect(); }
  });
  $("eye").addEventListener("click", function () {
    const input = $("key");
    input.type = input.type === "password" ? "text" : "password";
    $("eye").textContent = input.type === "password" ? "显示" : "隐藏";
  });
  $("btn-tools").addEventListener("click", async function () {
    if (!state.connected) { toast("请先连接", true); return; }
    try {
      const data = await request(API.tools);
      toast("tools/list 返回 " + ((data.tools || []).length) + " 个工具：" +
        (data.tools || []).map(function (t) { return t.name; }).join(", "));
      refreshTools();
    } catch (error) { toast("失败：" + error.message, true); }
  });
  $("btn-clear").addEventListener("click", clearHistory);
  $("btn-badkey").addEventListener("click", function () { errorDemo("bad-key"); });
  $("btn-badkey-http").addEventListener("click", errorHttpDemo);
  $("hist-filter").addEventListener("change", function () {
    state.historyFilter = $("hist-filter").value;
    state.historyPage = 0;
    renderHistory({ entries: state.history });
  });
  $("hist-prev").addEventListener("click", function () {
    if (state.historyPage > 0) {
      state.historyPage -= 1;
      renderHistory({ entries: state.history });
    }
  });
  $("hist-next").addEventListener("click", function () {
    state.historyPage += 1;
    renderHistory({ entries: state.history });
  });
  $("btn-unknown").addEventListener("click", function () { errorDemo("unknown-tool"); });
  $("btn-whitelist").addEventListener("click", function () { errorDemo("whitelist"); });
  document.querySelectorAll("button[data-tool]").forEach(function (button) {
    button.addEventListener("click", function () { callTool(button.getAttribute("data-tool")); });
  });

  // 首屏：先渲染静态骨架，再异步取数（失败也不白屏）。
  refreshStatus();
  if (state.key) {
    $("key").value = state.key;
    connect();
  }
  // 500ms 自刷新：GMP 摘要 + 历史；日志 1s 一次。
  setInterval(function () { refreshGmp(); refreshHistory(); refreshStatus(); }, 500);
  setInterval(refreshLogs, 1000);
})();
</script>
</body>
</html>)HTML";

}  // namespace demo02
