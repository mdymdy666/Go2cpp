/**
 * @file web_ui.cpp
 * @brief demo 03 的内嵌 Web UI（暗色仪表盘，无外部依赖、无 CDN）。
 *
 * 页面只通过**相对路径** `./api/...` 取数（在公网 `/demo/03/` 前缀下同样
 * 成立），每 500ms 刷新一次。6 张卡片与后端 ScenarioCatalog 的 6 个场景一一
 * 对应；首屏是服务端直出的骨架，JS 失败也不会白屏。
 */
#include "web_ui.hpp"

namespace demo03 {

std::string_view IndexHtml() {
    return R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Go2Cpp demo 03 · WebRTC 媒体栈</title>
<style>
  :root {
    --bg: #060a14;
    --bg2: #0a1224;
    --panel: rgba(15, 23, 42, 0.86);
    --panel2: #101a30;
    --line: #22304d;
    --line2: #2d4166;
    --text: #e6edf7;
    --muted: #8ea0bd;
    --cyan: #22d3ee;
    --green: #34d399;
    --pink: #f472b6;
    --amber: #fbbf24;
    --violet: #a78bfa;
    --red: #f87171;
    --mono: ui-monospace, "Cascadia Code", "SFMono-Regular", Consolas, monospace;
  }
  * { box-sizing: border-box; }
  html, body { margin: 0; padding: 0; }
  body {
    min-height: 100vh;
    color: var(--text);
    font-family: "Inter", "PingFang SC", "Microsoft YaHei", system-ui, sans-serif;
    background:
      radial-gradient(1100px 600px at 12% -10%, rgba(34, 211, 238, 0.10), transparent 60%),
      radial-gradient(900px 500px at 95% 0%, rgba(167, 139, 250, 0.12), transparent 55%),
      linear-gradient(180deg, #060a14 0%, #070d1b 55%, #050810 100%);
    background-attachment: fixed;
  }
  a { color: var(--cyan); text-decoration: none; }
  .topbar {
    position: sticky; top: 0; z-index: 20;
    display: flex; align-items: center; gap: 18px; flex-wrap: wrap;
    padding: 14px 26px;
    border-bottom: 1px solid var(--line);
    background: rgba(6, 10, 20, 0.82);
    backdrop-filter: blur(14px);
  }
  .brand { display: flex; align-items: center; gap: 12px; min-width: 320px; }
  .logo {
    width: 40px; height: 40px; border-radius: 12px;
    background: conic-gradient(from 210deg, #22d3ee, #a78bfa, #f472b6, #22d3ee);
    box-shadow: 0 0 22px rgba(34, 211, 238, 0.35);
    position: relative;
  }
  .logo::after {
    content: ""; position: absolute; inset: 7px; border-radius: 8px;
    background: #070d1b;
  }
  .brand h1 { margin: 0; font-size: 17px; letter-spacing: 0.3px; }
  .brand .sub { margin: 2px 0 0; color: var(--muted); font-size: 12px; }
  .status-pill {
    display: inline-flex; align-items: center; gap: 7px;
    padding: 6px 11px; border-radius: 999px;
    border: 1px solid var(--line2); color: var(--muted); font-size: 12px;
    background: rgba(16, 26, 48, 0.8);
  }
  .dot { width: 8px; height: 8px; border-radius: 50%; background: var(--muted); }
  .dot.live { background: var(--green); box-shadow: 0 0 10px var(--green); animation: pulse 1.4s infinite; }
  @keyframes pulse { 0%, 100% { opacity: 1; } 50% { opacity: 0.35; } }
  .spacer { flex: 1; }
  .controls { display: flex; gap: 9px; flex-wrap: wrap; }
  button {
    cursor: pointer; border: 1px solid var(--line2); border-radius: 9px;
    background: #14213a; color: var(--text); padding: 8px 13px;
    font-size: 12.5px; font-family: inherit; transition: all 0.16s ease;
  }
  button:hover:not(:disabled) { border-color: var(--cyan); background: #172a47; }
  button.primary {
    border-color: rgba(34, 211, 238, 0.6); color: #041019;
    background: linear-gradient(135deg, #67e8f9, #22d3ee);
    font-weight: 700;
  }
  button.primary:hover:not(:disabled) { filter: brightness(1.1); }
  button.ghost { background: transparent; color: var(--muted); }
  button:disabled { opacity: 0.42; cursor: not-allowed; }
  .clock { color: var(--muted); font-family: var(--mono); font-size: 12px; min-width: 140px; text-align: right; }
  main { padding: 22px 26px 34px; max-width: 1680px; margin: 0 auto; }
  .grid { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 18px; }
  @media (max-width: 1120px) { .grid { grid-template-columns: 1fr; } }
  .card {
    background: var(--panel);
    border: 1px solid var(--line);
    border-radius: 16px;
    overflow: hidden;
    display: flex; flex-direction: column;
    min-height: 360px;
    box-shadow: 0 18px 50px rgba(0, 0, 0, 0.28);
    position: relative;
  }
  .card::before {
    content: ""; position: absolute; top: 0; left: 0; right: 0; height: 2px;
    background: linear-gradient(90deg, transparent, var(--accent, var(--cyan)), transparent);
    opacity: 0.8;
  }
  .card-head {
    padding: 15px 17px 12px;
    display: flex; align-items: flex-start; gap: 12px;
    border-bottom: 1px solid rgba(34, 48, 77, 0.7);
  }
  .card-icon {
    width: 34px; height: 34px; border-radius: 10px; flex: 0 0 auto;
    display: grid; place-items: center;
    background: color-mix(in srgb, var(--accent, #22d3ee) 16%, transparent);
    border: 1px solid color-mix(in srgb, var(--accent, #22d3ee) 38%, transparent);
    color: var(--accent, #22d3ee); font-family: var(--mono); font-size: 15px; font-weight: 700;
  }
  .card-title { flex: 1; min-width: 0; }
  .card-title h2 { margin: 0; font-size: 14.5px; letter-spacing: 0.2px; }
  .card-title p { margin: 4px 0 0; color: var(--muted); font-size: 11.5px; line-height: 1.5; }
  .badge {
    flex: 0 0 auto; font-size: 11px; padding: 4px 9px; border-radius: 999px;
    border: 1px solid var(--line2); color: var(--muted); background: #0c1528;
    font-family: var(--mono);
  }
  .badge.running { color: var(--amber); border-color: rgba(251, 191, 36, 0.5); background: rgba(251, 191, 36, 0.08); }
  .badge.done { color: var(--green); border-color: rgba(52, 211, 153, 0.5); background: rgba(52, 211, 153, 0.08); }
  .badge.error { color: var(--red); border-color: rgba(248, 113, 113, 0.5); background: rgba(248, 113, 113, 0.08); }
  .card-body { padding: 12px 17px 15px; display: flex; flex-direction: column; gap: 11px; flex: 1; }
  .metrics {
    display: grid; grid-template-columns: repeat(4, minmax(0, 1fr)); gap: 8px;
  }
  @media (max-width: 720px) { .metrics { grid-template-columns: repeat(2, minmax(0, 1fr)); } }
  .metric {
    background: rgba(9, 16, 32, 0.72); border: 1px solid rgba(34, 48, 77, 0.75);
    border-radius: 10px; padding: 7px 9px; min-width: 0;
  }
  .metric .label { color: var(--muted); font-size: 10.5px; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .metric .value {
    margin-top: 3px; font-family: var(--mono); font-size: 15px; color: var(--text);
    white-space: nowrap; overflow: hidden; text-overflow: ellipsis;
  }
  .metric .unit { color: var(--muted); font-size: 10px; margin-left: 2px; }
  .charts { display: grid; grid-template-columns: 1fr; gap: 8px; }
  .chart-wrap {
    background: rgba(8, 14, 28, 0.6); border: 1px solid rgba(34, 48, 77, 0.65);
    border-radius: 10px; padding: 7px 9px 5px;
  }
  .chart-title { display: flex; align-items: center; gap: 8px; font-size: 10.5px; color: var(--muted); margin-bottom: 3px; }
  .legend { display: inline-flex; align-items: center; gap: 5px; margin-right: 9px; }
  .legend i { width: 7px; height: 7px; border-radius: 50%; display: inline-block; }
  canvas { width: 100%; height: 92px; display: block; }
  .card-log {
    margin-top: auto; max-height: 84px; overflow: hidden;
    font-family: var(--mono); font-size: 10.5px; line-height: 1.55;
    color: var(--muted); border-top: 1px dashed rgba(34, 48, 77, 0.55); padding-top: 7px;
  }
  .log-line { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .log-line .t { color: #586b8a; margin-right: 7px; }
  .log-line.ok { color: var(--green); }
  .log-line.warn { color: var(--amber); }
  .log-line.error { color: var(--red); }
  .card-foot {
    display: flex; align-items: center; gap: 9px;
    padding: 10px 17px 13px; border-top: 1px solid rgba(34, 48, 77, 0.6);
  }
  .summary { flex: 1; min-width: 0; color: var(--muted); font-size: 11px; line-height: 1.45;
    white-space: nowrap; overflow: hidden; text-overflow: ellipsis; }
  .summary strong { color: var(--text); font-weight: 500; }
  .p2p-path {
    display: flex; align-items: center; gap: 8px; padding: 7px 10px;
    border: 1px dashed rgba(52, 211, 153, 0.4); border-radius: 10px;
    background: rgba(52, 211, 153, 0.04); font-family: var(--mono); font-size: 10.5px;
    color: var(--muted);
  }
  .p2p-path .node { color: var(--green); }
  .p2p-path .line { flex: 1; height: 1px; background: linear-gradient(90deg, var(--green), transparent); position: relative; }
  .p2p-path .line::after {
    content: "→"; position: absolute; right: -2px; top: -8px; color: var(--green); font-size: 12px;
  }
  footer {
    max-width: 1680px; margin: 0 auto; padding: 0 26px 26px;
    color: #6f819f; font-size: 11px; line-height: 1.7;
  }
  footer code { color: var(--cyan); font-family: var(--mono); font-size: 10.5px; }
  .hint {
    max-width: 1680px; margin: 0 auto; padding: 0 26px 8px;
    color: var(--muted); font-size: 11.5px; line-height: 1.7;
  }
  .hint b { color: var(--text); font-weight: 600; }
  .toast {
    position: fixed; right: 20px; bottom: 20px; z-index: 50;
    background: #101a30; border: 1px solid var(--line2); border-radius: 10px;
    padding: 9px 13px; font-size: 12px; color: var(--text);
    box-shadow: 0 12px 30px rgba(0,0,0,0.4); opacity: 0; transform: translateY(8px);
    transition: all 0.2s ease; pointer-events: none;
  }
  .toast.show { opacity: 1; transform: translateY(0); }
  .toast.error { border-color: rgba(248,113,113,0.6); color: var(--red); }
  .skeleton-note { color: var(--muted); font-size: 11px; padding: 10px 0; }
  .inputs { display: flex; flex-wrap: wrap; gap: 7px; }
  .input-field {
    display: inline-flex; align-items: center; gap: 5px; padding: 4px 8px;
    border: 1px solid rgba(34, 48, 77, 0.75); border-radius: 8px;
    background: rgba(9, 16, 32, 0.72); color: var(--muted); font-size: 10.5px;
  }
  .input-field input {
    width: 52px; border: none; border-bottom: 1px solid transparent; background: transparent;
    color: var(--text); font-family: var(--mono); font-size: 11.5px; outline: none;
  }
  .input-field input:focus { border-bottom-color: var(--cyan); }
  .summary-panel {
    margin-top: 18px; background: var(--panel); border: 1px solid var(--line);
    border-radius: 16px; padding: 14px 16px 16px;
  }
  .summary-head { display: flex; align-items: baseline; gap: 12px; margin-bottom: 8px; flex-wrap: wrap; }
  .summary-head h2 { margin: 0; font-size: 14px; }
  .summary-head span { color: var(--muted); font-size: 11px; }
  .summary-table { width: 100%; border-collapse: collapse; font-size: 11.5px; table-layout: fixed; }
  .summary-table th {
    text-align: left; color: var(--muted); font-weight: 500;
    border-bottom: 1px solid var(--line2); padding: 6px 8px;
  }
  .summary-table td {
    border-bottom: 1px dashed rgba(34, 48, 77, 0.55); padding: 7px 8px;
    vertical-align: top; color: var(--text); word-break: break-word;
  }
  .summary-table th:nth-child(1), .summary-table td:nth-child(1) { width: 15%; }
  .summary-table th:nth-child(2), .summary-table td:nth-child(2) { width: 23%; }
  .summary-table th:nth-child(4), .summary-table td:nth-child(4) { width: 10%; }
  .summary-table th:nth-child(5), .summary-table td:nth-child(5) { width: 8%; }
  .summary-table tr.error td { color: var(--red); }
  .summary-table td.dur { font-family: var(--mono); white-space: nowrap; }
  .card-foot.error .summary { color: var(--red); }
</style>
</head>
<body>
  <header class="topbar">
    <div class="brand">
      <div class="logo"></div>
      <div>
        <h1>Go2Cpp demo 03 · WebRTC 媒体栈</h1>
        <div class="sub">RTP/RTCP · SRTP · Jitter · NACK/RTX · TWCC/GCC · P2P（端口 30303）</div>
      </div>
    </div>
    <div class="status-pill"><span id="live-dot" class="dot"></span><span id="live-text">连接中…</span></div>
    <div class="spacer"></div>
    <div class="controls">
      <button class="primary" id="run-all">一键全跑</button>
      <button id="reset">重置</button>
    </div>
    <div class="clock" id="clock">--:--:--</div>
  </header>

  <div class="hint">
    <b>怎么玩：</b>点卡片里的「运行」或右上角「一键全跑」。每个场景都在后台调用
    <b>项目自研的 <code>go2cpp::media</code></b>（不是 mock）：RTP 解析、RTCP 复合包、SRTP
    加解密、JitterBuffer、NackGenerator/RtxCache、TWCC/GCC、delta-I420 编解码。
    每张卡顶部的输入框可改丢包率 / 抖动 / RTT / 帧数，点「运行」按新输入重跑；
    「一键全跑」结束后页面底部给出场景 / 输入 / 输出 / 耗时汇总表。页面每 500ms 自刷新。
  </div>

  <main>
    <div class="grid" id="cards">
      <article class="card" data-id="rtp" style="--accent:#22d3ee">
        <div class="card-head">
          <div class="card-icon">R</div>
          <div class="card-title"><h2>RTP / RTCP 编解码</h2>
            <p>seq / timestamp / SSRC / payload，SR、RR、NACK、REMB 的生成与解析</p></div>
          <span class="badge" data-role="badge">idle</span>
        </div>
        <div class="card-body"><div class="skeleton-note">等待运行…</div></div>
      </article>
      <article class="card" data-id="srtp" style="--accent:#f472b6">
        <div class="card-head">
          <div class="card-icon">S</div>
          <div class="card-title"><h2>SRTP 加解密与认证</h2>
            <p>AES-CM + HMAC-SHA1 加密往返，篡改 tag 必须被拒绝，重放必须被拒绝</p></div>
          <span class="badge" data-role="badge">idle</span>
        </div>
        <div class="card-body"><div class="skeleton-note">等待运行…</div></div>
      </article>
      <article class="card" data-id="jitter" style="--accent:#fbbf24">
        <div class="card-head">
          <div class="card-icon">J</div>
          <div class="card-title"><h2>Jitter Buffer 重排</h2>
            <p>100ms 延迟抖动 + 8% 丢包 + 乱序到达，观察重排、迟到与丢包统计</p></div>
          <span class="badge" data-role="badge">idle</span>
        </div>
        <div class="card-body"><div class="skeleton-note">等待运行…</div></div>
      </article>
      <article class="card" data-id="nack" style="--accent:#a78bfa">
        <div class="card-head">
          <div class="card-icon">N</div>
          <div class="card-title"><h2>NACK / RTX 重传</h2>
            <p>接收端发现缺口 → NACK → 发送端从重传缓存命中 → 恢复率与重传字节</p></div>
          <span class="badge" data-role="badge">idle</span>
        </div>
        <div class="card-body"><div class="skeleton-note">等待运行…</div></div>
      </article>
      <article class="card" data-id="twcc" style="--accent:#34d399">
        <div class="card-head">
          <div class="card-icon">T</div>
          <div class="card-title"><h2>TWCC / GCC 带宽估计</h2>
            <p>接收端 TWCC 反馈 → GccCongestionController → 目标码率曲线</p></div>
          <span class="badge" data-role="badge">idle</span>
        </div>
        <div class="card-body"><div class="skeleton-note">等待运行…</div></div>
      </article>
      <article class="card" data-id="p2p" style="--accent:#22d3ee">
        <div class="card-head">
          <div class="card-icon">P</div>
          <div class="card-title"><h2>P2P 媒体经 ICE 通道</h2>
            <p>A/B 两个逻辑端点，真实 UDP socket 打洞，delta-I420 编码 + SRTP 加密</p></div>
          <span class="badge" data-role="badge">idle</span>
        </div>
        <div class="card-body"><div class="skeleton-note">等待运行…</div></div>
      </article>
    </div>

    <section class="summary-panel" id="run-summary" hidden>
      <div class="summary-head">
        <h2>一键全跑 · 汇总</h2>
        <span id="summary-meta">场景 / 输入 / 输出 / 耗时；数字全部来自 src/media 实测</span>
      </div>
      <table class="summary-table">
        <thead><tr><th>场景</th><th>输入（本次实际值）</th><th>输出（前 4 项指标）</th><th>耗时</th><th>状态</th></tr></thead>
        <tbody id="summary-body"></tbody>
      </table>
    </section>
  </main>

  <footer>
    复用的真实模块：<code>src/media/rtp_packet.cpp</code> ·
    <code>src/media/rtcp_packet.cpp</code> · <code>src/media/srtp.cpp</code> ·
    <code>src/media/srtcp.cpp</code> · <code>src/media/jitter_buffer.cpp</code> ·
    <code>src/media/rtx.cpp</code> · <code>src/media/twcc.cpp</code> ·
    <code>src/media/gcc_controller.cpp</code> · <code>src/media/pacer.cpp</code> ·
    <code>src/media/codec.cpp</code> · <code>src/media/codec_delta.cpp</code> ·
    <code>src/media/frame.cpp</code><br>
    Go2Cpp demo suite · 03-media-webrtc · 单进程 · 127.0.0.1:30303 · 数据每 500ms 刷新
  </footer>

  <div class="toast" id="toast"></div>

<script>
(() => {
  "use strict";

  const META = [
    { id: "rtp",    title: "RTP / RTCP 编解码", accent: "#22d3ee", icon: "R" },
    { id: "srtp",   title: "SRTP 加解密与认证", accent: "#f472b6", icon: "S" },
    { id: "jitter", title: "Jitter Buffer 重排", accent: "#fbbf24", icon: "J" },
    { id: "nack",   title: "NACK / RTX 重传", accent: "#a78bfa", icon: "N" },
    { id: "twcc",   title: "TWCC / GCC 带宽估计", accent: "#34d399", icon: "T" },
    { id: "p2p",    title: "P2P 媒体经 ICE 通道", accent: "#22d3ee", icon: "P" }
  ];

  // 相对路径：根路径下等于 "./api/"；反代在 /demo/03/ 下等于 "/demo/03/api/"。
  // 不用绝对 "/api/" 是为了公网子路径部署时不会打到站点根。
  const API_ROOT = (() => {
    let path = window.location.pathname;
    if (!path.endsWith("/")) { path += "/"; }
    return path + "api/";
  })();

  const cards = new Map();
  let summaryVisible = false;
  let refreshTimer = null;
  let inFlight = false;
  let lastStatus = null;

  const $ = (id) => document.getElementById(id);

  function escapeHtml(text) {
    return String(text == null ? "" : text)
      .replaceAll("&", "&amp;").replaceAll("<", "&lt;").replaceAll(">", "&gt;")
      .replaceAll('"', "&quot;").replaceAll("'", "&#39;");
  }

  function fmtClock(date) {
    const pad = (n) => String(n).padStart(2, "0");
    return `${pad(date.getHours())}:${pad(date.getMinutes())}:${pad(date.getSeconds())}`;
  }

  function toast(text, isError) {
    const el = $("toast");
    el.textContent = text;
    el.classList.toggle("error", !!isError);
    el.classList.add("show");
    window.clearTimeout(toast._timer);
    toast._timer = window.setTimeout(() => el.classList.remove("show"), 2600);
  }

  function buildCard(meta) {
    const card = document.querySelector(`.card[data-id="${meta.id}"]`);
    if (!card) { return null; }
    card.style.setProperty("--accent", meta.accent);
    const body = card.querySelector(".card-body");
    body.innerHTML = `
      <div class="inputs" data-role="inputs"></div>
      <div class="metrics" data-role="metrics"></div>
      <div class="charts" data-role="charts"></div>
      <div class="p2p-path" data-role="path" style="display:none">
        <span class="node">A · sender</span><span class="line"></span><span class="node">B · receiver</span>
      </div>
      <div class="card-log" data-role="log"></div>
    `;
    const foot = document.createElement("div");
    foot.className = "card-foot";
    const summary = document.createElement("div");
    summary.className = "summary";
    summary.dataset.role = "summary";
    summary.textContent = "点击「运行」开始";
    const run = document.createElement("button");
    run.textContent = "运行";
    run.dataset.role = "run";
    run.addEventListener("click", () => runScenario(meta.id));
    foot.appendChild(summary);
    foot.appendChild(run);
    card.appendChild(foot);
    const entry = {
      meta,
      card,
      body,
      inputs: body.querySelector('[data-role="inputs"]'),
      metrics: body.querySelector('[data-role="metrics"]'),
      charts: body.querySelector('[data-role="charts"]'),
      path: body.querySelector('[data-role="path"]'),
      log: body.querySelector('[data-role="log"]'),
      summary,
      badge: card.querySelector('[data-role="badge"]'),
      run,
      canvases: [],
      lastSeries: null
    };
    cards.set(meta.id, entry);
    return entry;
  }

  function renderInputs(entry, params) {
    if (!params || !params.length) { entry.inputs.innerHTML = ""; return; }
    entry.inputs.innerHTML = params.map((p) => `
      <label class="input-field" title="${escapeHtml(p.hint || p.label)}">
        <span>${escapeHtml(p.label)}</span>
        <input type="number" data-param="${escapeHtml(p.key)}" value="${escapeHtml(String(p.default))}"
               min="${escapeHtml(String(p.min))}" max="${escapeHtml(String(p.max))}"
               step="${escapeHtml(String(p.step))}">
        <span>${escapeHtml(p.unit || "")}</span>
      </label>`).join("");
  }

  function collectParams(entry) {
    const out = {};
    entry.inputs.querySelectorAll("input[data-param]").forEach((input) => {
      const value = Number(input.value);
      if (Number.isFinite(value)) { out[input.dataset.param] = value; }
    });
    return out;
  }

  function setBadge(entry, status) {
    const names = { idle: "idle", running: "running", done: "done", error: "error" };
    entry.badge.textContent = names[status] || status;
    entry.badge.className = "badge " + (status || "idle");
    entry.run.disabled = status === "running";
    entry.run.textContent = status === "running" ? "运行中…" : "运行";
  }

  function renderMetrics(entry, metrics) {
    if (!metrics || !metrics.length) {
      entry.metrics.innerHTML = '<div class="metric"><div class="label">暂无数据</div><div class="value">—</div></div>';
      return;
    }
    entry.metrics.innerHTML = metrics.map((m) => `
      <div class="metric" title="${escapeHtml(m.hint || m.label)}">
        <div class="label">${escapeHtml(m.label)}</div>
        <div class="value">${escapeHtml(m.value)}<span class="unit">${escapeHtml(m.unit || "")}</span></div>
      </div>
    `).join("");
  }

  function ensureCanvases(entry, series) {
    const signature = series.map((s) => s.name).join("|");
    if (entry.lastSeries === signature && entry.canvases.length === series.length) {
      return;
    }
    entry.charts.innerHTML = "";
    entry.canvases = [];
    for (const line of series) {
      const wrap = document.createElement("div");
      wrap.className = "chart-wrap";
      const title = document.createElement("div");
      title.className = "chart-title";
      title.innerHTML = `<span class="legend"><i style="background:${escapeHtml(line.color || "#22d3ee")}"></i>${escapeHtml(line.name)}</span><span>${escapeHtml(line.unit || "")}</span>`;
      const canvas = document.createElement("canvas");
      wrap.appendChild(title);
      wrap.appendChild(canvas);
      entry.charts.appendChild(wrap);
      entry.canvases.push(canvas);
    }
    entry.lastSeries = signature;
  }

  function drawChart(canvas, line) {
    const dpr = window.devicePixelRatio || 1;
    const cssWidth = canvas.clientWidth || 320;
    const cssHeight = canvas.clientHeight || 92;
    const width = Math.max(1, Math.floor(cssWidth * dpr));
    const height = Math.max(1, Math.floor(cssHeight * dpr));
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    const ctx = canvas.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, cssWidth, cssHeight);
    const padLeft = 4, padRight = 4, padTop = 8, padBottom = 6;
    const plotW = cssWidth - padLeft - padRight;
    const plotH = cssHeight - padTop - padBottom;
    const points = (line.points || []).filter((p) => Number.isFinite(p.x) && Number.isFinite(p.y));
    if (points.length === 0) {
      ctx.fillStyle = "#64748b";
      ctx.font = "10px ui-monospace, monospace";
      ctx.fillText("等待数据…", padLeft + 4, cssHeight / 2);
      return;
    }
    let minX = points[0].x, maxX = points[0].x;
    let minY = points[0].y, maxY = points[0].y;
    for (const p of points) {
      minX = Math.min(minX, p.x); maxX = Math.max(maxX, p.x);
      minY = Math.min(minY, p.y); maxY = Math.max(maxY, p.y);
    }
    if (maxX === minX) { maxX = minX + 1; }
    if (maxY === minY) { maxY = minY + 1; }
    const padY = (maxY - minY) * 0.12;
    minY -= padY; maxY += padY;
    const xOf = (x) => padLeft + ((x - minX) / (maxX - minX)) * plotW;
    const yOf = (y) => padTop + (1 - (y - minY) / (maxY - minY)) * plotH;

    ctx.strokeStyle = "rgba(45, 65, 102, 0.55)";
    ctx.lineWidth = 1;
    for (let i = 0; i <= 3; i++) {
      const y = padTop + (plotH * i) / 3;
      ctx.beginPath(); ctx.moveTo(padLeft, y); ctx.lineTo(padLeft + plotW, y); ctx.stroke();
    }
    ctx.fillStyle = "#64748b";
    ctx.font = "9px ui-monospace, monospace";
    ctx.fillText(maxY.toFixed(1), padLeft + 2, padTop + 6);
    ctx.fillText(minY.toFixed(1), padLeft + 2, padTop + plotH);

    const color = line.color || "#22d3ee";
    const gradient = ctx.createLinearGradient(0, padTop, 0, padTop + plotH);
    gradient.addColorStop(0, color + "55");
    gradient.addColorStop(1, color + "00");
    ctx.beginPath();
    points.forEach((p, i) => {
      const x = xOf(p.x), y = yOf(p.y);
      if (i === 0) { ctx.moveTo(x, y); } else { ctx.lineTo(x, y); }
    });
    ctx.strokeStyle = color;
    ctx.lineWidth = 1.6;
    ctx.stroke();
    ctx.lineTo(xOf(points[points.length - 1].x), padTop + plotH);
    ctx.lineTo(xOf(points[0].x), padTop + plotH);
    ctx.closePath();
    ctx.fillStyle = gradient;
    ctx.fill();
    const last = points[points.length - 1];
    ctx.beginPath();
    ctx.arc(xOf(last.x), yOf(last.y), 2.6, 0, Math.PI * 2);
    ctx.fillStyle = color;
    ctx.fill();
    ctx.strokeStyle = "#e6edf7";
    ctx.lineWidth = 0.9;
    ctx.stroke();
  }

  function renderLog(entry, lines) {
    if (!lines || !lines.length) {
      entry.log.innerHTML = '<div class="log-line">尚无日志</div>';
      return;
    }
    entry.log.innerHTML = lines.slice(-6).map((line) => {
      const d = new Date(line.at_ms || Date.now());
      return `<div class="log-line ${escapeHtml(line.level || "info")}"><span class="t">${fmtClock(d)}</span>${escapeHtml(line.text)}</div>`;
    }).join("");
  }

  function renderCard(entry, data) {
    setBadge(entry, data.status);
    entry.card.querySelector(".card-title p").textContent = data.subtitle || entry.meta.title;
    renderMetrics(entry, data.metrics);
    const series = data.series || [];
    ensureCanvases(entry, series);
    series.forEach((line, i) => { if (entry.canvases[i]) { drawChart(entry.canvases[i], line); } });
    renderLog(entry, data.log);
    const phase = data.phase ? ` · ${data.phase}` : "";
    const foot = entry.card.querySelector(".card-foot");
    if (foot) { foot.classList.toggle("error", data.status === "error"); }
    entry.summary.innerHTML = `<strong>${escapeHtml(data.status === "done" ? data.summary || "完成" : data.error || data.summary || "等待运行")}</strong>${escapeHtml(phase)}`;
    entry.path.style.display = data.id === "p2p" ? "flex" : "none";
  }

  function renderSummary(status) {
    const panel = $("run-summary");
    if (!summaryVisible) { panel.hidden = true; return; }
    panel.hidden = false;
    const rows = (status.scenarios || []).map((s) => {
      const inputs = (s.inputs || []).map((i) => `${i.label} ${i.value}${i.unit}`).join(" · ") || "默认";
      const outputs = (s.metrics || []).slice(0, 4)
        .map((m) => `${m.label} ${m.value}${m.unit}`).join(" · ") || "—";
      const dur = s.status === "running" ? "运行中…" : (typeof s.duration_ms === "number" ? `${s.duration_ms} ms` : "—");
      return `<tr class="${s.status === "error" ? "error" : ""}">`
        + `<td>${escapeHtml(s.title)}</td><td>${escapeHtml(inputs)}</td>`
        + `<td>${escapeHtml(outputs)}</td><td class="dur">${escapeHtml(dur)}</td>`
        + `<td>${escapeHtml(s.status)}</td></tr>`;
    });
    $("summary-body").innerHTML = rows.join("");
    const done = (status.scenarios || []).filter((s) => s.status === "done").length;
    const failed = (status.scenarios || []).filter((s) => s.status === "error").length;
    $("summary-meta").textContent = `完成 ${done}/6` + (failed ? ` · 失败 ${failed}` : "")
      + " · 输入 / 输出 / 耗时均来自真实场景执行";
  }

  function updateTopbar(status) {
    const running = status.running;
    $("live-dot").classList.toggle("live", !!running);
    $("live-text").textContent = running
      ? `运行中 · ${status.scenarios.filter((s) => s.status === "running").length} 个场景`
      : `就绪 · ${status.scenario_count} 个场景`;
    $("run-all").disabled = running;
    $("clock").textContent = fmtClock(new Date());
  }

  async function refresh() {
    if (inFlight) { return; }
    inFlight = true;
    try {
      const response = await fetch(API_ROOT + "status", { cache: "no-store" });
      if (!response.ok) { throw new Error("HTTP " + response.status); }
      const status = await response.json();
      lastStatus = status;
      updateTopbar(status);
      for (const scenario of status.scenarios || []) {
        const entry = cards.get(scenario.id);
        if (entry) { renderCard(entry, scenario); }
      }
      renderSummary(status);
    } catch (error) {
      $("live-text").textContent = "连接失败（重试中）";
      $("live-dot").classList.remove("live");
      if (!lastStatus) {
        toast("无法连接服务：" + error.message, true);
      }
    } finally {
      inFlight = false;
    }
  }

  async function postJson(path, body) {
    const response = await fetch(API_ROOT + path, {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: body ? JSON.stringify(body) : "{}",
      cache: "no-store"
    });
    let payload = null;
    try { payload = await response.json(); } catch (_) { /* 非 JSON 响应 */ }
    if (!response.ok) {
      const message = payload && payload.error ? payload.error : ("HTTP " + response.status);
      throw new Error(message);
    }
    return payload;
  }

  async function runScenario(id) {
    const entry = cards.get(id);
    try {
      await postJson("run/" + encodeURIComponent(id), entry ? collectParams(entry) : {});
      toast("已启动：" + id + (entry ? "（按卡片输入）" : ""));
      refresh();
    } catch (error) {
      toast("启动失败：" + error.message, true);
    }
  }

  async function runAll() {
    let started = 0;
    const errors = [];
    for (const entry of cards.values()) {
      if (entry.run.disabled) { continue; }
      try {
        await postJson("run/" + encodeURIComponent(entry.meta.id), collectParams(entry));
        ++started;
      } catch (error) {
        errors.push(entry.meta.id + ": " + error.message);
      }
    }
    summaryVisible = true;
    if (errors.length) {
      toast("全跑启动 " + started + " 个；失败 " + errors.join("；"), true);
    } else {
      toast("已启动 " + started + " 个场景（使用各卡片当前输入）");
    }
    refresh();
  }

  async function resetAll() {
    if (!window.confirm("清空全部场景结果并停止运行中的场景？")) { return; }
    try {
      await postJson("reset");
      summaryVisible = false;
      $("run-summary").hidden = true;
      toast("已重置");
      refresh();
    } catch (error) {
      toast("重置失败：" + error.message, true);
    }
  }

  async function loadMeta() {
    try {
      const response = await fetch(API_ROOT + "meta", { cache: "no-store" });
      if (!response.ok) { return; }
      const meta = await response.json();
      for (const scenario of meta.scenarios || []) {
        const entry = cards.get(scenario.id);
        if (entry) { renderInputs(entry, scenario.params || []); }
      }
    } catch (error) {
      // 输入控件是增强项；meta 拉取失败时仍可点「运行」使用后端默认值。
      console.warn("demo03 meta 拉取失败", error);
    }
  }

  function scheduleRefresh() {
    window.clearInterval(refreshTimer);
    const interval = document.hidden ? 2000 : 500;
    refreshTimer = window.setInterval(refresh, interval);
  }

  function init() {
    for (const meta of META) { buildCard(meta); }
    $("run-all").addEventListener("click", runAll);
    $("reset").addEventListener("click", resetAll);
    document.addEventListener("visibilitychange", scheduleRefresh);
    loadMeta();
    refresh();
    scheduleRefresh();
    window.setInterval(() => { $("clock").textContent = fmtClock(new Date()); }, 1000);
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", init);
  } else {
    init();
  }
})();
</script>
</body>
</html>
)HTML";
}

}  // namespace demo03
