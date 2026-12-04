#pragma once

/**
 * @file ui_html.hpp
 * @brief demo 04 的暗色仪表盘（单文件内嵌 HTML/CSS/JS，无外部资源）。
 *
 * @details 页面只依赖 5 个只读/触发端点：
 *          `/health`、`/api/state`、`/api/run`、`/api/run_all`、`/api/reset`、
 *          `/api/public_probe`。所有请求都基于 `location.pathname` 计算相对
 *          路径，因此同一份 HTML 可以同时工作于：
 *
 *          - `http://127.0.0.1:30304/`
 *          - `https://host/demo/04/`（反向代理）
 *          - `https://host/demo/04`（无尾斜杠，JS 自动补 `/`）
 *
 *          500 ms 轮询 `/api/state`，只更新变化过的 DOM 节点；日志区域只在
 *          用户本来就在底部时自动滚动，避免把人正在看的日志顶走。
 *
 * @copyright MIT License
 */

namespace demo04 {

inline constexpr const char* kDashboardHtml = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>demo 04 · P2P 公网穿透实验台</title>
<style>
:root {
  --bg: #070b10;
  --bg-soft: #0b111a;
  --panel: #0f1722;
  --panel-2: #121d2b;
  --line: #1e3146;
  --line-soft: #162536;
  --text: #d7e4f2;
  --muted: #7f96ad;
  --dim: #5b7086;
  --cyan: #22d3ee;
  --blue: #38bdf8;
  --green: #34d399;
  --violet: #a78bfa;
  --amber: #fbbf24;
  --pink: #f472b6;
  --red: #fb7185;
  --radius: 14px;
  --mono: "SFMono-Regular", Consolas, "Liberation Mono", Menlo, monospace;
}
* { box-sizing: border-box; }
html, body { margin: 0; padding: 0; }
body {
  min-height: 100vh;
  color: var(--text);
  background:
    radial-gradient(900px 420px at 8% -8%, rgba(34, 211, 238, .14), transparent 60%),
    radial-gradient(820px 420px at 92% 0%, rgba(167, 139, 250, .12), transparent 58%),
    radial-gradient(700px 500px at 50% 110%, rgba(52, 211, 153, .07), transparent 60%),
    var(--bg);
  font-family: "Inter", "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif;
  font-size: 14px;
  line-height: 1.55;
}
a { color: var(--cyan); }
.top {
  position: sticky; top: 0; z-index: 20;
  display: flex; align-items: center; justify-content: space-between; gap: 18px;
  padding: 18px 26px;
  background: rgba(7, 11, 16, .82);
  backdrop-filter: blur(14px);
  border-bottom: 1px solid var(--line-soft);
}
.brand { display: flex; align-items: center; gap: 14px; min-width: 0; }
.logo {
  width: 48px; height: 48px; flex: 0 0 48px; border-radius: 13px;
  display: grid; place-items: center;
  font: 700 18px/1 var(--mono); letter-spacing: .5px; color: #041016;
  background: linear-gradient(145deg, #67e8f9, #22d3ee 45%, #0ea5e9);
  box-shadow: 0 0 28px rgba(34, 211, 238, .25);
}
.brand h1 { margin: 0; font-size: 20px; letter-spacing: .2px; white-space: nowrap; }
.brand p { margin: 2px 0 0; color: var(--muted); font-size: 12.5px; }
.live { display: flex; align-items: center; gap: 14px; color: var(--muted); font: 12px var(--mono); white-space: nowrap; }
.dot { width: 9px; height: 9px; border-radius: 50%; background: var(--red); box-shadow: 0 0 10px currentColor; display: inline-block; margin-right: 7px; }
.dot.ok { background: var(--green); }
main { max-width: 1560px; margin: 0 auto; padding: 20px 26px 48px; }
.toolbar {
  display: flex; flex-wrap: wrap; align-items: center; gap: 10px;
  padding: 13px 15px; margin-bottom: 16px;
  border: 1px solid var(--line); border-radius: var(--radius);
  background: linear-gradient(180deg, rgba(18, 29, 43, .9), rgba(11, 17, 26, .9));
}
.toolbar .spacer { flex: 1 1 auto; }
.toolbar label { color: var(--muted); font-size: 12.5px; }
select {
  color: var(--text); background: #0a1420; border: 1px solid var(--line);
  border-radius: 9px; padding: 7px 9px; font: 12.5px var(--mono); outline: none;
}
button {
  cursor: pointer; border: 1px solid var(--line); border-radius: 9px;
  padding: 8px 14px; font: 600 12.5px/1 "Inter", "Microsoft YaHei", sans-serif;
  color: var(--text); background: #122032; transition: .18s ease;
}
button:hover:not(:disabled) { border-color: #2d5575; background: #172b42; transform: translateY(-1px); }
button:disabled { opacity: .45; cursor: not-allowed; transform: none; }
button.primary { color: #041016; border-color: transparent; background: linear-gradient(135deg, #67e8f9, #22d3ee); }
button.primary:hover:not(:disabled) { background: linear-gradient(135deg, #a5f3fc, #67e8f9); }
button.ghost { background: transparent; }
button.danger { color: #fecdd3; border-color: #4c2530; background: #2a151c; }
.stats {
  display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 10px;
  margin-bottom: 16px;
}
.stat {
  padding: 11px 13px; border-radius: 12px; border: 1px solid var(--line-soft);
  background: rgba(15, 23, 34, .78);
}
.stat .k { color: var(--dim); font-size: 11.5px; letter-spacing: .4px; }
.stat .v { font: 600 18px var(--mono); margin-top: 3px; }
.stat .v small { font-size: 11px; color: var(--muted); font-weight: 400; }
.progress { height: 5px; margin-top: 8px; border-radius: 99px; background: #132233; overflow: hidden; }
.progress i { display: block; height: 100%; width: 0; border-radius: 99px; background: linear-gradient(90deg, #22d3ee, #34d399); transition: width .35s ease; }
.probe-panel {
  margin-bottom: 16px; padding: 12px 15px; border-radius: 12px;
  border: 1px dashed var(--line); color: var(--muted); font-size: 12.5px;
  background: rgba(11, 17, 26, .55);
}
.probe-panel.ok { border-color: rgba(52, 211, 153, .45); color: #b7f7de; }
.probe-panel.bad { border-color: rgba(251, 113, 133, .45); color: #ffd1d9; }
.probe-panel b { color: var(--text); }
.grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(520px, 1fr)); gap: 16px; }
.card {
  display: flex; flex-direction: column; min-width: 0;
  border: 1px solid var(--line); border-radius: var(--radius); overflow: hidden;
  background: linear-gradient(180deg, rgba(18, 29, 43, .96), rgba(11, 17, 26, .96));
  box-shadow: 0 14px 34px rgba(0, 0, 0, .24);
}
.card.running { border-color: rgba(34, 211, 238, .55); box-shadow: 0 0 0 1px rgba(34, 211, 238, .12), 0 18px 42px rgba(0, 0, 0, .3); }
.card.error { border-color: rgba(251, 113, 133, .45); }
.card-head { display: flex; align-items: flex-start; gap: 12px; padding: 14px 15px 11px; border-bottom: 1px solid var(--line-soft); }
.card-no { font: 700 11px var(--mono); color: var(--dim); border: 1px solid var(--line); border-radius: 7px; padding: 3px 6px; margin-top: 2px; }
.card-title { min-width: 0; flex: 1; }
.card-title h2 { margin: 0; font-size: 15.5px; letter-spacing: .2px; }
.card-title p { margin: 2px 0 0; color: var(--muted); font-size: 11.5px; }
.card-actions { display: flex; flex-direction: column; align-items: flex-end; gap: 6px; }
.status { font: 600 10.5px var(--mono); letter-spacing: .4px; padding: 3px 8px; border-radius: 99px; border: 1px solid var(--line); color: var(--muted); white-space: nowrap; }
.status.idle { color: var(--dim); }
.status.queued { color: var(--amber); border-color: rgba(251, 191, 36, .35); background: rgba(251, 191, 36, .07); }
.status.running { color: var(--cyan); border-color: rgba(34, 211, 238, .4); background: rgba(34, 211, 238, .08); animation: pulse 1.4s ease-in-out infinite; }
.status.done { color: var(--green); border-color: rgba(52, 211, 153, .35); background: rgba(52, 211, 153, .07); }
.status.error { color: var(--red); border-color: rgba(251, 113, 133, .4); background: rgba(251, 113, 133, .08); }
@keyframes pulse { 0%,100% { opacity: 1; } 50% { opacity: .55; } }
.card-body { padding: 12px 15px 14px; display: flex; flex-direction: column; gap: 10px; min-height: 210px; }
.summary { color: #b8cadb; font-size: 12.5px; min-height: 19px; }
.summary.err { color: #ffc2cc; }
.metrics { display: flex; flex-wrap: wrap; gap: 6px; }
.chip { display: inline-flex; align-items: baseline; gap: 6px; border: 1px solid var(--line-soft); background: #0b1623; border-radius: 8px; padding: 4px 8px; font-size: 11px; color: var(--muted); }
.chip b { color: var(--text); font: 600 11.5px var(--mono); }
.table-wrap { max-height: 250px; overflow: auto; border: 1px solid var(--line-soft); border-radius: 9px; }
table { width: 100%; border-collapse: collapse; font-size: 11.5px; }
th { position: sticky; top: 0; z-index: 1; text-align: left; color: #9cb3c8; font-weight: 600; background: #0d1927; border-bottom: 1px solid var(--line); padding: 7px 9px; white-space: nowrap; }
td { padding: 6px 9px; border-bottom: 1px solid rgba(30, 49, 70, .5); color: #c4d5e6; vertical-align: top; word-break: break-word; }
tr:last-child td { border-bottom: 0; }
tbody tr:hover td { background: rgba(34, 211, 238, .035); }
.empty { padding: 18px; text-align: center; color: var(--dim); font-size: 12px; }
.log {
  margin: 0; padding: 9px 10px; max-height: 190px; min-height: 82px; overflow: auto;
  border: 1px solid var(--line-soft); border-radius: 9px; background: #070e16;
  color: #92a9bf; font: 11px/1.6 var(--mono); white-space: pre-wrap; word-break: break-word;
}
.card-foot { display: flex; justify-content: space-between; gap: 10px; padding: 0 15px 12px; color: var(--dim); font: 10.5px var(--mono); }
.note { margin-top: 18px; padding: 13px 15px; border: 1px solid var(--line-soft); border-radius: 12px; color: var(--dim); font-size: 11.5px; background: rgba(11, 17, 26, .5); }
.note b { color: var(--muted); }
.noscript { padding: 18px; color: var(--amber); }
@media (max-width: 640px) {
  .top { padding: 13px 14px; align-items: flex-start; }
  .brand h1 { font-size: 16px; white-space: normal; }
  .brand p { display: none; }
  .live { display: none; }
  main { padding: 13px 12px 34px; }
  .grid { grid-template-columns: 1fr; }
  .card-title h2 { font-size: 14px; }
}

.runsum { margin: 0 0 16px; border: 1px solid var(--line); border-radius: var(--radius); background: rgba(15, 23, 34, .82); overflow: hidden; }
.runsum[hidden] { display: none; }
.runsum-head { display: flex; align-items: center; justify-content: space-between; gap: 12px; padding: 11px 14px; border-bottom: 1px solid var(--line-soft); }
.runsum-head b { color: var(--cyan); font-size: 13px; }
.runsum-head span { color: var(--muted); font: 11.5px var(--mono); }
.runsum table { width: 100%; border-collapse: collapse; font-size: 12.5px; }
.runsum th, .runsum td { padding: 8px 12px; border-bottom: 1px solid var(--line-soft); text-align: left; vertical-align: top; }
.runsum th { color: var(--dim); font-weight: 600; background: rgba(10, 18, 28, .6); white-space: nowrap; }
.runsum tbody tr:last-child td { border-bottom: 0; }
.runsum tfoot td { color: var(--muted); background: rgba(10, 18, 28, .45); }
.runsum .ok { color: var(--green); font-weight: 600; }
.runsum .bad { color: var(--red); font-weight: 600; }
.runsum .idle { color: var(--muted); }
</style>
</head>
<body>
<header class="top">
  <div class="brand">
    <div class="logo">04</div>
    <div>
      <h1>P2P 公网穿透实验台</h1>
      <p>STUN · ICE 候选 · UDP 打洞 · TURN 兜底 · NAT 探测 · 生产端口只读探测</p>
    </div>
  </div>
  <div class="live">
    <span><i id="conn-dot" class="dot"></i><span id="conn-text">连接中…</span></span>
    <span id="clock">--:--:--</span>
  </div>
</header>
<main>
  <section class="toolbar">
    <button id="run-all" class="primary">一键全跑</button>
    <button id="reset" class="ghost">重置结果</button>
    <div class="spacer"></div>
    <label for="probe-target">公网目标</label>
    <select id="probe-target">
      <option value="production">8.148.80.173:30003（生产 TCP ICE，只读）</option>
    </select>
    <button id="probe">公网只读探测</button>
  </section>

  <section class="stats" id="stats">
    <div class="stat"><div class="k">完成进度</div><div class="v" id="stat-progress">0 / 6</div><div class="progress"><i id="progress-bar"></i></div></div>
    <div class="stat"><div class="k">运行状态</div><div class="v" id="stat-state">等待连接</div></div>
    <div class="stat"><div class="k">队列</div><div class="v" id="stat-queue">0</div></div>
    <div class="stat"><div class="k">监听端口</div><div class="v" id="stat-port">30304</div></div>
    <div class="stat"><div class="k">进程运行</div><div class="v" id="stat-uptime">--</div></div>
    <div class="stat"><div class="k">失败卡片</div><div class="v" id="stat-errors">0</div></div>
  </section>

  <section class="runsum" id="runsum" hidden>
    <div class="runsum-head">
      <b>一键全跑汇总</b>
      <span id="runsum-meta">--</span>
    </div>
    <table>
      <thead><tr><th>场景</th><th>结果</th><th>耗时</th><th>摘要</th></tr></thead>
      <tbody id="runsum-body"></tbody>
      <tfoot><tr><td colspan="2">合计（串行执行）</td><td id="runsum-total">--</td><td>6 张卡按 UI 顺序依次运行</td></tr></tfoot>
    </table>
  </section>

  <section class="probe-panel" id="probe-panel">
    公网只读探测尚未执行。点击右上「公网只读探测」会对 <b>8.148.80.173:30003</b> 做一次 TCP connect，握手成功后立即关闭，<b>不发送任何应用数据</b>。
  </section>

  <section class="grid" id="grid">
    <div class="empty" style="grid-column:1/-1">正在连接 demo04 服务，加载六张实验卡…</div>
  </section>

  <section class="note">
    <b>说明：</b>本页每 <b>500 ms</b> 轮询 <code>./api/state</code>；所有请求都基于当前路径计算相对地址，因此本机
    <code>http://127.0.0.1:30304/</code> 与公网 <code>/demo/04/</code> 使用同一份页面。实验卡串行执行：STUN、候选、打洞、
    TURN、NAT、本机网络信息。NAT 卡里的 Symmetric 直连失败是<b>预期结果</b>，用于对照 TURN 中继兜底。
  </section>
  <noscript><div class="noscript">此页面需要启用 JavaScript 才能轮询实验状态。</div></noscript>
</main>
<script>
(function () {
  "use strict";
  var API = (function () {
    var path = window.location.pathname;
    if (path.slice(-11) === "/index.html") { path = path.slice(0, -10); }
    if (path.slice(-1) !== "/") { path += "/"; }
    return path + "api/";
  })();
  var CARD_ORDER = ["stun", "candidates", "punch", "turn", "nat", "netinfo"];
  var STATUS_TEXT = { idle: "未运行", queued: "已排队", running: "运行中", done: "完成", error: "失败" };
  var dom = {};
  var latest = null;
  var fetching = false;
  var probeBusy = false;

  function $(id) { return document.getElementById(id); }
  function setText(node, text) { if (node) { node.textContent = text; } }
  function make(tag, cls, text) {
    var node = document.createElement(tag);
    if (cls) { node.className = cls; }
    if (text !== undefined && text !== null) { node.textContent = text; }
    return node;
  }
  function fmtDuration(ms) {
    if (!ms || ms < 0) { return "--"; }
    if (ms < 1000) { return ms + " ms"; }
    return (ms / 1000).toFixed(2) + " s";
  }
  function fmtUptime(ms) {
    var total = Math.floor((ms || 0) / 1000);
    var h = Math.floor(total / 3600), m = Math.floor((total % 3600) / 60), s = total % 60;
    return (h > 0 ? h + "h " : "") + m + "m " + s + "s";
  }
  function setConnection(ok, text) {
    var dot = $("conn-dot");
    if (dot) { dot.className = "dot" + (ok ? " ok" : ""); }
    setText($("conn-text"), text);
  }
  async function getJson(path, timeoutMs) {
    var controller = new AbortController();
    var timer = setTimeout(function () { controller.abort(); }, timeoutMs || 8000);
    try {
      var response = await fetch(API + path, { cache: "no-store", signal: controller.signal });
      var text = await response.text();
      if (!response.ok) { throw new Error("HTTP " + response.status + " " + text.slice(0, 120)); }
      return JSON.parse(text);
    } finally {
      clearTimeout(timer);
    }
  }

  function ensureCard(card) {
    if (dom[card.id]) { return dom[card.id]; }
    var article = make("article", "card");
    article.id = "card-" + card.id;
    article.style.setProperty("--accent", card.accent || "#22d3ee");
    var head = make("div", "card-head");
    var no = make("div", "card-no", String(CARD_ORDER.indexOf(card.id) + 1).padStart(2, "0"));
    var title = make("div", "card-title");
    title.appendChild(make("h2", null, card.title));
    title.appendChild(make("p", null, card.subtitle));
    var actions = make("div", "card-actions");
    var status = make("span", "status idle", "未运行");
    var button = make("button", null, "运行");
    button.type = "button";
    button.addEventListener("click", function () { runCard(card.id); });
    actions.appendChild(status);
    actions.appendChild(button);
    head.appendChild(no); head.appendChild(title); head.appendChild(actions);

    var body = make("div", "card-body");
    var summary = make("div", "summary", "尚未运行");
    var metrics = make("div", "metrics");
    var tableWrap = make("div", "table-wrap");
    var table = make("table");
    var thead = make("thead");
    var tbody = make("tbody");
    table.appendChild(thead); table.appendChild(tbody);
    tableWrap.appendChild(table);
    var log = make("pre", "log", "等待运行…");
    body.appendChild(summary); body.appendChild(metrics); body.appendChild(tableWrap);
    body.appendChild(log);

    var foot = make("div", "card-foot");
    var footLeft = make("span", null, "id: " + card.id);
    var footRight = make("span", null, "尚未运行");
    foot.appendChild(footLeft); foot.appendChild(footRight);
    article.appendChild(head); article.appendChild(body); article.appendChild(foot);

    $("grid").appendChild(article);
    var refs = { article: article, status: status, button: button, summary: summary,
                 metrics: metrics, thead: thead, tbody: tbody, table: table,
                 tableWrap: tableWrap, log: log, foot: footRight };
    dom[card.id] = refs;
    return refs;
  }

  function renderTable(refs, card) {
    var columns = card.columns || [];
    var rows = card.rows || [];
    refs.thead.textContent = "";
    refs.tbody.textContent = "";
    refs.tableWrap.textContent = "";
    if (!columns.length) {
      refs.tableWrap.appendChild(make("div", "empty", "暂无结果表"));
      return;
    }
    refs.tableWrap.appendChild(refs.table);
    var headRow = make("tr");
    columns.forEach(function (column) { headRow.appendChild(make("th", null, column)); });
    refs.thead.appendChild(headRow);
    rows.forEach(function (row) {
      var tr = make("tr");
      for (var i = 0; i < columns.length; i++) {
        tr.appendChild(make("td", null, row[i] === undefined ? "" : row[i]));
      }
      refs.tbody.appendChild(tr);
    });
  }

  function renderCard(card) {
    var refs = ensureCard(card);
    refs.article.className = "card " + (card.status === "running" ? "running" : "") +
      (card.status === "error" ? "error" : "");
    refs.status.className = "status " + card.status;
    setText(refs.status, STATUS_TEXT[card.status] || card.status);
    refs.button.disabled = card.status === "running" || card.status === "queued";
    refs.button.textContent = card.status === "running" ? "运行中…" :
      (card.status === "queued" ? "已排队" : "运行");
    refs.summary.className = "summary" + (card.status === "error" ? " err" : "");
    setText(refs.summary, card.summary || "尚未运行");
    refs.metrics.textContent = "";
    (card.metrics || []).forEach(function (metric) {
      var chip = make("span", "chip");
      chip.appendChild(make("span", null, metric.key));
      chip.appendChild(make("b", null, metric.value));
      refs.metrics.appendChild(chip);
    });
    renderTable(refs, card);
    var logNode = refs.log;
    var atBottom = logNode.scrollTop + logNode.clientHeight + 24 >= logNode.scrollHeight;
    var text = (card.logs && card.logs.length) ? card.logs.join("\n") : "暂无日志";
    if (logNode.textContent !== text) {
      logNode.textContent = text;
      if (atBottom) { logNode.scrollTop = logNode.scrollHeight; }
    }
    setText(refs.foot, (card.run_count || 0) + " 次运行 · " + fmtDuration(card.duration_ms));
  }

  function renderRunSummary(state) {
    var panel = $("runsum");
    if (!panel) { return; }
    var cards = state.cards || [];
    var settled = cards.length === 6 && cards.every(function (card) {
      return card.status === "done" || card.status === "error";
    });
    if (!state.run_all_count || !settled) {
      panel.hidden = true;
      return;
    }
    panel.hidden = false;
    setText($("runsum-meta"), "第 " + state.run_all_count + " 次 · " +
      (state.run_all_at || "--") + " · 6 张卡 / 串行");
    var body = $("runsum-body");
    body.textContent = "";
    var total = 0;
    for (var i = 0; i < CARD_ORDER.length; i++) {
      var card = null;
      for (var j = 0; j < cards.length; j++) {
        if (cards[j].id === CARD_ORDER[i]) { card = cards[j]; break; }
      }
      if (!card) { continue; }
      var tr = make("tr");
      tr.appendChild(make("td", null, card.title));
      var cls = card.status === "error" ? "bad" : (card.status === "done" ? "ok" : "idle");
      var text = card.status === "error" ? "失败" :
        (card.status === "done" ? "成功" : (STATUS_TEXT[card.status] || card.status));
      tr.appendChild(make("td", cls, text));
      total += card.duration_ms || 0;
      tr.appendChild(make("td", null, (card.duration_ms || 0) + " ms"));
      tr.appendChild(make("td", null, card.summary || ""));
      body.appendChild(tr);
    }
    setText($("runsum-total"), fmtDuration(total));
  }

  function renderProbe(probe) {
    var panel = $("probe-panel");
    if (!panel) { return; }
    if (!probe || !probe.attempted) {
      panel.className = "probe-panel";
      panel.innerHTML = "公网只读探测尚未执行。点击右上「公网只读探测」会对 <b>8.148.80.173:30003</b> 做一次 TCP connect，握手成功后立即关闭，<b>不发送任何应用数据</b>。";
      return;
    }
    panel.className = "probe-panel " + (probe.connected ? "ok" : "bad");
    var parts = [];
    parts.push("<b>" + (probe.connected ? "TCP 已连接" : "TCP 连接失败") + "</b> · " + probe.target);
    if (probe.connected) {
      parts.push("connect " + Number(probe.connect_ms || 0).toFixed(2) + " ms");
      if (probe.local) { parts.push("本地 " + probe.local); }
      if (probe.remote) { parts.push("对端 " + probe.remote); }
      parts.push("发送 " + (probe.bytes_sent || 0) + " 字节");
    } else if (probe.error) {
      parts.push(probe.error);
    }
    if (probe.timestamp) { parts.push(probe.timestamp); }
    panel.innerHTML = parts.join(" · ");
  }

  function renderStats(state) {
    var summary = state.summary || {};
    var cards = state.cards || [];
    var done = summary.done || 0;
    setText($("stat-progress"), done + " / " + (summary.total || cards.length || 6));
    var bar = $("progress-bar");
    if (bar) { bar.style.width = ((done / Math.max(1, summary.total || 6)) * 100).toFixed(1) + "%"; }
    var stateText = "空闲";
    if (summary.running) { stateText = "运行 " + (state.current || ""); }
    else if (summary.queued) { stateText = "排队 " + summary.queued; }
    else if (summary.errors) { stateText = "有失败卡片"; }
    setText($("stat-state"), stateText);
    setText($("stat-queue"), String(state.queue || 0));
    setText($("stat-port"), String(state.port || 30304));
    setText($("stat-uptime"), fmtUptime(state.uptime_ms));
    setText($("stat-errors"), String(summary.errors || 0));
    setText($("clock"), state.now || "--:--:--");
    if (state.cards && state.cards.length) {
      var grid = $("grid");
      var placeholder = grid.querySelector(".empty");
      if (placeholder) { placeholder.remove(); }
    }
  }

  function render(state) {
    latest = state;
    renderStats(state);
    var cards = state.cards || [];
    for (var i = 0; i < CARD_ORDER.length; i++) {
      for (var j = 0; j < cards.length; j++) {
        if (cards[j].id === CARD_ORDER[i]) { renderCard(cards[j]); break; }
      }
    }
    renderRunSummary(state);
    renderProbe(state.public_probe);
    setConnection(true, "实时 · 500ms");
  }

  async function refresh() {
    if (fetching) { return; }
    fetching = true;
    try {
      var state = await getJson("state", 6000);
      render(state);
    } catch (error) {
      setConnection(false, "连接中断");
      var stateText = $("stat-state");
      if (stateText) { stateText.textContent = "无法连接: " + String(error.message || error).slice(0, 80); }
    } finally {
      fetching = false;
    }
  }

  async function runCard(id) {
    try {
      await getJson("run?card=" + encodeURIComponent(id), 8000);
      refresh();
    } catch (error) {
      setConnection(false, "触发失败");
    }
  }

  async function runAll() {
    try {
      await getJson("run_all", 8000);
      refresh();
    } catch (error) {
      setConnection(false, "触发失败");
    }
  }

  async function resetAll() {
    if (!window.confirm("清空所有卡片结果与日志？（正在运行的卡片会继续）")) { return; }
    try { await getJson("reset", 8000); refresh(); } catch (error) { setConnection(false, "重置失败"); }
  }

  async function publicProbe() {
    if (probeBusy) { return; }
    probeBusy = true;
    var button = $("probe");
    if (button) { button.disabled = true; button.textContent = "探测中…"; }
    try {
      var result = await getJson("public_probe", 5000);
      renderProbe({ attempted: true, connected: result.connected, target: result.target,
                    connect_ms: result.connect_ms, local: result.local, remote: result.remote,
                    bytes_sent: result.bytes_sent, error: result.error,
                    timestamp: "刚刚" });
    } catch (error) {
      renderProbe({ attempted: true, connected: false, target: "8.148.80.173:30003",
                    error: String(error.message || error) });
    } finally {
      probeBusy = false;
      if (button) { button.disabled = false; button.textContent = "公网只读探测"; }
      refresh();
    }
  }

  $("run-all").addEventListener("click", runAll);
  $("reset").addEventListener("click", resetAll);
  $("probe").addEventListener("click", publicProbe);
  refresh();
  setInterval(refresh, 500);
})();
</script>
</body>
</html>
)HTML";

}  // namespace demo04
