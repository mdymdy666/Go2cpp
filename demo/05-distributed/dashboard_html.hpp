#pragma once

/**
 * @file dashboard_html.hpp
 * @brief demo05 的暗色仪表盘（内联 HTML/CSS/JS，无外部依赖、无 CDN）。
 *
 * ## 设计约束
 *
 * 1. **相对路径**：JS 从 `location.pathname` 推导根路径，请求
 *    `<root>api/snapshot`；因此直接访问 `:30305/` 与被 `/demo/05/`
 *    反向代理都能工作；
 * 2. **不白屏**：HTML 骨架在 JS 之前就渲染；JS 失败只改状态徽标与
 *    「离线」提示，不清空已有内容；
 * 3. **500ms 自刷新**：`setInterval(refresh, 500)`；按钮动作完成后也会
 *    立即刷新一次；
 * 4. **暗色**：背景 #0a0e14，卡片 #111823，边框 #1f2b3a，强调色青/紫/橙；
 * 5. **无 innerHTML 注入用户数据**：节点/事件/记录全部用 `textContent`
 *    构建 DOM；静态骨架才用模板字符串。
 *
 * ## 页面结构
 *
 * - 顶栏：连接状态、端口、运行时长、一键场景、重置；
 * - 英雄区：当前 leader / term / 选主耗时 / 活跃租约；
 * - 集群拓扑：每个节点一张卡（role / phase / lease / renew / lock）；
 * - 能力卡片：选主、租约、锁、一致性、故障注入、场景进度；
 * - 底部：实时事件日志（最近 100 条）。
 */

namespace demo05 {

inline constexpr char kDashboardHtml[] = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>05 · 分布式能力演示 · Go2Cpp</title>
<style>
:root{
  --bg:#0a0e14;
  --bg-soft:#0e141d;
  --panel:#111823;
  --panel-2:#151f2c;
  --line:#1f2b3a;
  --line-soft:#182331;
  --text:#dbe7f5;
  --muted:#8094aa;
  --faint:#5b6c80;
  --cyan:#39d4d4;
  --blue:#5aa9ff;
  --violet:#a78bfa;
  --green:#3ddc97;
  --amber:#f5b94c;
  --red:#ff6b6b;
  --radius:14px;
  --shadow:0 12px 32px rgba(0,0,0,.35);
}
*{box-sizing:border-box}
html,body{margin:0;padding:0}
body{
  background:
    radial-gradient(1200px 600px at 15% -10%, rgba(57,212,212,.09), transparent 60%),
    radial-gradient(900px 520px at 100% 0%, rgba(167,139,250,.10), transparent 55%),
    var(--bg);
  color:var(--text);
  font-family:"Inter","PingFang SC","Hiragino Sans GB","Microsoft YaHei",
    "Noto Sans CJK SC",system-ui,sans-serif;
  font-size:14px;
  line-height:1.5;
  min-height:100vh;
}
a{color:var(--cyan);text-decoration:none}
button{font-family:inherit}
code,.mono{
  font-family:"JetBrains Mono","SFMono-Regular",Consolas,"Liberation Mono",monospace;
  font-size:12px;
}
.topbar{
  position:sticky;top:0;z-index:20;
  display:flex;align-items:center;justify-content:space-between;gap:18px;
  padding:14px 26px;
  background:rgba(10,14,20,.86);
  backdrop-filter:blur(14px);
  border-bottom:1px solid var(--line-soft);
}
.brand{display:flex;align-items:center;gap:14px;min-width:0}
.logo{
  width:44px;height:44px;border-radius:12px;flex:none;
  display:flex;align-items:center;justify-content:center;
  font-weight:800;font-size:17px;letter-spacing:.5px;
  color:#041016;
  background:linear-gradient(135deg,var(--cyan),var(--blue));
  box-shadow:0 6px 18px rgba(57,212,212,.30);
}
.brand h1{margin:0;font-size:18px;font-weight:700;letter-spacing:.3px}
.brand p{margin:2px 0 0;color:var(--muted);font-size:12px}
.topmeta{display:flex;align-items:center;gap:8px;flex-wrap:wrap;justify-content:flex-end}
.badge{
  display:inline-flex;align-items:center;gap:6px;
  padding:5px 10px;border-radius:999px;
  border:1px solid var(--line);
  background:var(--bg-soft);
  color:var(--muted);font-size:12px;white-space:nowrap;
}
.badge .dot{width:7px;height:7px;border-radius:50%;background:var(--faint)}
.badge.ok{color:var(--green);border-color:rgba(61,220,151,.30)}
.badge.ok .dot{background:var(--green);box-shadow:0 0 10px var(--green)}
.badge.warn{color:var(--amber);border-color:rgba(245,185,76,.30)}
.badge.warn .dot{background:var(--amber);box-shadow:0 0 10px var(--amber)}
.badge.err{color:var(--red);border-color:rgba(255,107,107,.30)}
.badge.err .dot{background:var(--red);box-shadow:0 0 10px var(--red)}
button{
  border:1px solid var(--line);
  background:var(--panel-2);
  color:var(--text);
  padding:8px 13px;border-radius:10px;
  font-size:13px;font-weight:600;cursor:pointer;
  transition:border-color .15s,background .15s,transform .05s;
}
button:hover{border-color:#2b3b4f;background:#1a2635}
button:active{transform:translateY(1px)}
button.primary{
  border-color:rgba(57,212,212,.45);
  background:linear-gradient(135deg,rgba(57,212,212,.22),rgba(90,169,255,.18));
  color:#d8ffff;
}
button.primary:hover{border-color:rgba(57,212,212,.8)}
button.danger{
  border-color:rgba(255,107,107,.40);
  background:rgba(255,107,107,.10);color:#ffd2d2;
}
button.danger:hover{border-color:rgba(255,107,107,.75)}
button.ghost{background:transparent;color:var(--muted)}
button:disabled{opacity:.45;cursor:not-allowed;transform:none}
main{max-width:1520px;margin:0 auto;padding:22px 26px 42px}
.hero{
  display:grid;grid-template-columns:minmax(280px,1fr) minmax(0,2.2fr);
  gap:16px;margin-bottom:16px;
}
.hero-leader{
  position:relative;overflow:hidden;
  border:1px solid var(--line);border-radius:var(--radius);
  background:
    radial-gradient(420px 180px at 0% 0%, rgba(57,212,212,.16), transparent 70%),
    linear-gradient(160deg,var(--panel-2),var(--panel));
  padding:18px 20px;box-shadow:var(--shadow);
}
.hero-leader .eyebrow{
  color:var(--muted);font-size:11px;letter-spacing:.18em;text-transform:uppercase;
}
.hero-leader .leader-name{
  margin:6px 0 2px;font-size:34px;font-weight:800;letter-spacing:.5px;
  color:#e9fbff;
}
.hero-leader .leader-sub{color:var(--muted);font-size:12px}
.hero-leader .term{
  position:absolute;right:18px;top:16px;text-align:right;
}
.hero-leader .term b{display:block;font-size:26px;color:var(--cyan);line-height:1.1}
.hero-leader .term span{color:var(--faint);font-size:11px;letter-spacing:.12em}
.hero-leader .leader-pill{
  margin-top:12px;display:inline-flex;align-items:center;gap:8px;
  padding:5px 10px;border-radius:999px;
  background:rgba(61,220,151,.10);border:1px solid rgba(61,220,151,.30);
  color:var(--green);font-size:12px;
}
.stats{display:grid;grid-template-columns:repeat(4,minmax(0,1fr));gap:12px}
.stat{
  border:1px solid var(--line);border-radius:12px;background:var(--panel);
  padding:13px 14px;min-height:82px;
}
.stat .k{color:var(--muted);font-size:11px;letter-spacing:.06em}
.stat .v{margin-top:4px;font-size:23px;font-weight:750;color:#eaf4ff}
.stat .v small{font-size:12px;color:var(--muted);font-weight:500;margin-left:3px}
.stat .s{margin-top:2px;color:var(--faint);font-size:11px}
.stat.good .v{color:var(--green)}
.stat.warn .v{color:var(--amber)}
.stat.bad .v{color:var(--red)}
.stat.info .v{color:var(--cyan)}
.panel{
  border:1px solid var(--line);border-radius:var(--radius);
  background:linear-gradient(180deg,var(--panel),var(--bg-soft));
  box-shadow:var(--shadow);margin-bottom:16px;overflow:hidden;
}
.panel-head{
  display:flex;align-items:baseline;justify-content:space-between;gap:12px;
  padding:14px 18px 10px;border-bottom:1px solid var(--line-soft);
}
.panel-head h2{margin:0;font-size:15px;font-weight:700;letter-spacing:.2px}
.panel-head p{margin:0;color:var(--faint);font-size:11px}
.panel-body{padding:16px 18px 18px}
.topo-svg{
  width:100%;height:auto;display:block;margin-bottom:14px;
  border:1px solid var(--line);border-radius:12px;
  background:
    radial-gradient(620px 220px at 50% 0%, rgba(57,212,212,.08), transparent 70%),
    var(--bg-soft);
}
.topo-svg .link{stroke:#2a3a4e;stroke-width:1.6;fill:none}
.topo-svg .link.ok{stroke:rgba(57,212,212,.55)}
.topo-svg .link.bad{stroke:rgba(255,107,107,.65);stroke-dasharray:6 5}
.topo-svg .ring{fill:none;stroke:rgba(57,212,212,.20);stroke-width:1;stroke-dasharray:3 6}
.topo-svg .node-body{fill:#141e2b;stroke:#2a3a4e;stroke-width:1.6}
.topo-svg .node-body.leader{fill:rgba(57,212,212,.14);stroke:var(--cyan);stroke-width:2.4}
.topo-svg .node-body.down{stroke:var(--red);fill:rgba(255,107,107,.10)}
.topo-svg .node-body.part{stroke:var(--amber);fill:rgba(245,185,76,.10)}
.topo-svg text{font-family:"JetBrains Mono",Consolas,monospace}
.topo-svg .nid{fill:var(--text);font-size:15px;font-weight:700;text-anchor:middle}
.topo-svg .nrole{fill:var(--muted);font-size:10px;text-anchor:middle;letter-spacing:.08em}
.topo-svg .nterm{fill:var(--cyan);font-size:11px;text-anchor:middle}
.topo-svg .cap{fill:var(--faint);font-size:10px;text-anchor:middle;letter-spacing:.1em}
.topology{display:grid;grid-template-columns:repeat(5,minmax(0,1fr));gap:12px}
@media (max-width:1180px){.topology{grid-template-columns:repeat(3,minmax(0,1fr))}}
@media (max-width:760px){
  .topology{grid-template-columns:repeat(2,minmax(0,1fr))}
  .stats{grid-template-columns:repeat(2,minmax(0,1fr))}
  .hero{grid-template-columns:1fr}
}
.node{
  position:relative;border:1px solid var(--line);border-radius:12px;
  background:var(--panel-2);padding:13px 13px 11px;
  transition:border-color .2s,box-shadow .2s;
}
.node.leader{
  border-color:rgba(57,212,212,.65);
  box-shadow:0 0 0 1px rgba(57,212,212,.18),0 10px 26px rgba(57,212,212,.10);
}
.node.down{opacity:.62;border-style:dashed}
.node.partitioned{border-color:rgba(245,185,76,.55)}
.node .node-top{display:flex;align-items:center;justify-content:space-between}
.node .node-id{font-weight:800;font-size:16px;letter-spacing:.4px}
.node .node-role{
  font-size:10px;letter-spacing:.10em;text-transform:uppercase;
  padding:3px 7px;border-radius:999px;border:1px solid var(--line);
  color:var(--muted);
}
.node.leader .node-role{
  color:#052a2a;background:var(--cyan);border-color:var(--cyan);font-weight:800;
}
.node.partitioned .node-role{color:var(--amber);border-color:rgba(245,185,76,.5)}
.node.down .node-role{color:var(--red);border-color:rgba(255,107,107,.4)}
.node .node-endpoint{color:var(--faint);font-size:10px;margin:2px 0 8px}
.node .node-row{display:flex;justify-content:space-between;font-size:11px;color:var(--muted);padding:2px 0}
.node .node-row b{color:var(--text);font-weight:600}
.node .bar{height:4px;border-radius:99px;background:#0b121b;margin-top:8px;overflow:hidden}
.node .bar i{display:block;height:100%;background:linear-gradient(90deg,var(--cyan),var(--blue));width:0}
.node .node-foot{display:flex;justify-content:space-between;margin-top:8px;font-size:10px;color:var(--faint)}
.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:16px;margin-bottom:16px}
@media (max-width:1240px){.grid{grid-template-columns:repeat(2,minmax(0,1fr))}}
@media (max-width:820px){.grid{grid-template-columns:1fr}}
.card{
  display:flex;flex-direction:column;
  border:1px solid var(--line);border-radius:var(--radius);
  background:linear-gradient(180deg,var(--panel),var(--bg-soft));
  box-shadow:var(--shadow);min-height:260px;overflow:hidden;
}
.card .card-head{
  display:flex;align-items:center;justify-content:space-between;gap:10px;
  padding:13px 16px 10px;border-bottom:1px solid var(--line-soft);
}
.card .card-head h3{margin:0;font-size:14px;font-weight:700}
.card .card-head .kicker{color:var(--faint);font-size:10px;letter-spacing:.14em;text-transform:uppercase}
.card .card-body{padding:13px 16px 16px;display:flex;flex-direction:column;gap:10px;flex:1}
.card .card-foot{margin-top:auto;display:flex;gap:8px;flex-wrap:wrap}
.kv{display:flex;justify-content:space-between;gap:10px;font-size:12px;color:var(--muted);padding:3px 0}
.kv b{color:var(--text);font-weight:650}
.hint{color:var(--faint);font-size:11px;line-height:1.45}
.big-num{font-size:26px;font-weight:800;color:var(--cyan);line-height:1.1}
.big-num.warn{color:var(--amber)}
.big-num.bad{color:var(--red)}
.big-num.good{color:var(--green)}
.split{display:grid;grid-template-columns:1fr 1fr;gap:10px}
table{width:100%;border-collapse:collapse;font-size:11.5px}
th,td{text-align:left;padding:6px 7px;border-bottom:1px solid var(--line-soft);white-space:nowrap}
th{color:var(--faint);font-weight:600;font-size:10.5px;letter-spacing:.04em}
td{color:var(--muted)}
td b{color:var(--text);font-weight:600}
tr:last-child td{border-bottom:none}
.tag{
  display:inline-block;padding:1px 6px;border-radius:5px;font-size:10px;
  border:1px solid var(--line);color:var(--muted);
}
.tag.service{color:var(--blue);border-color:rgba(90,169,255,.35)}
.tag.lock{color:var(--violet);border-color:rgba(167,139,250,.35)}
.tag.election{color:var(--cyan);border-color:rgba(57,212,212,.35)}
.tag.leader{color:#052a2a;background:var(--cyan);border-color:var(--cyan);font-weight:700}
.list{display:flex;flex-direction:column;gap:6px;max-height:190px;overflow:auto}
.row-item{
  display:flex;align-items:center;justify-content:space-between;gap:8px;
  padding:6px 9px;border:1px solid var(--line-soft);border-radius:8px;
  background:rgba(255,255,255,.012);font-size:11.5px;
}
.row-item .left{color:var(--muted);min-width:0;overflow:hidden;text-overflow:ellipsis}
.row-item .right{color:var(--text);font-weight:600;white-space:nowrap}
.row-item .right.mono{font-size:11px;color:var(--cyan)}
.field{display:flex;flex-direction:column;gap:5px;font-size:11px;color:var(--muted)}
.field input,.field select{
  width:100%;padding:7px 9px;border-radius:8px;
  border:1px solid var(--line);background:#0b121b;color:var(--text);
  font-family:inherit;font-size:12px;outline:none;
}
.field input:focus,.field select:focus{border-color:rgba(57,212,212,.55)}
.progress{
  height:8px;border-radius:99px;background:#0b121b;border:1px solid var(--line-soft);
  overflow:hidden;
}
.progress i{display:block;height:100%;width:0;background:linear-gradient(90deg,var(--cyan),var(--violet));transition:width .3s}
.steps{display:flex;flex-direction:column;gap:5px;max-height:220px;overflow:auto}
.step{
  display:flex;align-items:flex-start;gap:8px;padding:5px 7px;border-radius:7px;
  border:1px solid transparent;font-size:11.5px;
}
.step .idx{color:var(--faint);font-family:"JetBrains Mono",monospace;font-size:10px;min-width:18px}
.step .body{flex:1;min-width:0}
.step .title{color:var(--muted)}
.step .detail{color:var(--faint);font-size:10.5px;margin-top:1px}
.step.running{border-color:rgba(245,185,76,.35);background:rgba(245,185,76,.05)}
.step.running .title{color:var(--amber)}
.step.ok .title{color:var(--green)}
.step.failed{border-color:rgba(255,107,107,.35);background:rgba(255,107,107,.06)}
.step.failed .title{color:var(--red)}
.events{
  display:flex;flex-direction:column;gap:4px;max-height:340px;overflow:auto;
  font-family:"JetBrains Mono",monospace;font-size:11px;
}
.ev{display:flex;gap:8px;align-items:baseline;padding:4px 6px;border-radius:6px}
.ev:hover{background:rgba(255,255,255,.02)}
.ev .ts{color:var(--faint);min-width:74px}
.ev .lv{min-width:42px;text-transform:uppercase;font-size:9.5px;letter-spacing:.08em}
.ev.info .lv{color:var(--blue)}
.ev.ok .lv{color:var(--green)}
.ev.warn .lv{color:var(--amber)}
.ev.error .lv{color:var(--red)}
.ev .cat{color:var(--faint);min-width:88px}
.ev .msg{color:var(--text);word-break:break-word}
.foot{
  display:flex;justify-content:space-between;gap:16px;flex-wrap:wrap;
  color:var(--faint);font-size:11px;padding:10px 2px 0;
}
.toast{
  position:fixed;right:22px;bottom:22px;z-index:60;
  display:flex;flex-direction:column;gap:8px;max-width:420px;
}
.toast .item{
  padding:10px 13px;border-radius:10px;border:1px solid var(--line);
  background:#141d29;color:var(--text);font-size:12px;box-shadow:var(--shadow);
  animation:slide .2s ease-out;
}
.toast .item.err{border-color:rgba(255,107,107,.5);color:#ffd2d2}
@keyframes slide{from{transform:translateY(8px);opacity:0}to{transform:translateY(0);opacity:1}}
.offline-banner{
  display:none;margin:0 0 16px;padding:10px 14px;border-radius:10px;
  border:1px solid rgba(255,107,107,.5);background:rgba(255,107,107,.08);
  color:#ffd2d2;font-size:12px;
}
.offline-banner.show{display:block}
</style>
</head>
<body>
<header class="topbar">
  <div class="brand">
    <div class="logo">05</div>
    <div>
      <h1>分布式能力演示</h1>
      <p>多节点 · 选主 · 租约 · 分布式锁 · 一致性 · 故障注入 · 全部来自 src/distributed</p>
    </div>
  </div>
  <div class="topmeta">
    <span class="badge warn" id="conn-badge"><span class="dot"></span><span id="conn-text">连接中…</span></span>
    <span class="badge">HTTP :30305</span>
    <span class="badge" id="coord-badge">协调者 :—</span>
    <span class="badge" id="uptime-badge">uptime —</span>
    <button class="primary" id="btn-scenario">▶ 一键跑全部场景</button>
    <button class="ghost" id="btn-reset">重置</button>
  </div>
</header>

<main>
  <div class="offline-banner" id="offline-banner">
    无法连接后端 API。请确认 <code>demo05_distributed</code> 正在 30305 端口运行；
    页面本身不会白屏，数据恢复后会自动刷新。
  </div>

  <section class="hero">
    <div class="hero-leader">
      <div class="eyebrow">current leader</div>
      <div class="leader-name" id="hero-leader">—</div>
      <div class="leader-sub" id="hero-sub">等待协调者选出 leader…</div>
      <div class="leader-pill" id="hero-pill"><span class="dot"></span><span id="hero-pill-text">选举中</span></div>
      <div class="term"><b id="hero-term">0</b><span>term / epoch</span></div>
    </div>
    <div class="stats">
      <div class="stat info"><div class="k">逻辑节点</div><div class="v" id="stat-nodes">—</div><div class="s" id="stat-nodes-sub">独立 socket + 线程</div></div>
      <div class="stat"><div class="k">活跃租约</div><div class="v" id="stat-leases">—</div><div class="s" id="stat-leases-sub">服务 / 锁 / 选举</div></div>
      <div class="stat good"><div class="k">选主切换</div><div class="v" id="stat-failover">—<small>ms</small></div><div class="s" id="stat-failover-sub">最近一次 kill→新主</div></div>
      <div class="stat"><div class="k">锁授予 / 冲突</div><div class="v" id="stat-locks">—</div><div class="s" id="stat-locks-sub">fencing 单调</div></div>
      <div class="stat"><div class="k">租约过期</div><div class="v" id="stat-expiry">—<small>ms</small></div><div class="s" id="stat-expiry-sub">停止续约→释放</div></div>
      <div class="stat"><div class="k">分区恢复</div><div class="v" id="stat-partition">—<small>ms</small></div><div class="s" id="stat-partition-sub">过期→重新加入</div></div>
      <div class="stat info"><div class="k">读己之写</div><div class="v" id="stat-ryw">—<small>ms</small></div><div class="s" id="stat-ryw-sub">leader 写→follower 读</div></div>
      <div class="stat"><div class="k">场景进度</div><div class="v" id="stat-scenario">0/8</div><div class="s" id="stat-scenario-sub">一键跑全部</div></div>
    </div>
  </section>

  <section class="panel">
    <div class="panel-head">
      <h2>集群拓扑</h2>
      <p>每节点一条独立 TCP 连接 · 角色 / 租约 / 续约 / 锁状态</p>
    </div>
    <div class="panel-body">
      <svg class="topo-svg" id="topology-svg" viewBox="0 0 1000 270" role="img"
           aria-label="集群拓扑：中心为 leader，周围为 follower，连线实时反映复制链路"></svg>
      <div class="topology" id="topology">
        <div class="node"><div class="node-top"><div class="node-id">A</div><div class="node-role">等待</div></div><div class="node-endpoint">—</div></div>
        <div class="node"><div class="node-top"><div class="node-id">B</div><div class="node-role">等待</div></div><div class="node-endpoint">—</div></div>
        <div class="node"><div class="node-top"><div class="node-id">C</div><div class="node-role">等待</div></div><div class="node-endpoint">—</div></div>
        <div class="node"><div class="node-top"><div class="node-id">D</div><div class="node-role">等待</div></div><div class="node-endpoint">—</div></div>
        <div class="node"><div class="node-top"><div class="node-id">E</div><div class="node-role">等待</div></div><div class="node-endpoint">—</div></div>
      </div>
    </div>
  </section>

  <section class="grid">
    <article class="card" id="card-election">
      <div class="card-head"><h3>选主</h3><span class="kicker">leader election</span></div>
      <div class="card-body">
        <div class="kv"><span>当前 leader</span><b id="election-leader">—</b></div>
        <div class="kv"><span>任期 epoch</span><b id="election-epoch">—</b></div>
        <div class="kv"><span>候选者</span><b id="election-candidates">—</b></div>
        <div class="split">
          <div><div class="hint">最近切换耗时</div><div class="big-num" id="election-failover">— ms</div></div>
          <div><div class="hint">切换次数</div><div class="big-num" id="election-total">0</div></div>
        </div>
        <div class="hint">kill 当前 leader 后：socket 断开、停止续约；协调者在 TTL 到期后剔除候选并自动改选下一个编号最小的候选者。</div>
        <div class="card-foot">
          <button class="danger" id="btn-kill">Kill 当前 leader</button>
        </div>
      </div>
    </article>

    <article class="card" id="card-lease">
      <div class="card-head"><h3>租约</h3><span class="kicker">lease table</span></div>
      <div class="card-body">
        <div class="kv"><span>租约总数</span><b id="lease-count">—</b></div>
        <div class="kv"><span>协调者累计过期</span><b id="lease-expired-total">—</b></div>
        <div class="hint">暂停一个节点的服务租约续约，TTL 到期后协调者把它从服务发现中剔除；恢复续约会拿到新 lease。</div>
        <div class="split">
          <label class="field">节点
            <select id="lease-node"></select>
          </label>
          <label class="field">操作
            <select id="lease-action">
              <option value="1">暂停续约</option>
              <option value="0">恢复续约</option>
            </select>
          </label>
        </div>
        <div class="list" id="lease-list"></div>
        <div class="card-foot">
          <button id="btn-lease">执行租约操作</button>
          <button class="ghost" id="btn-lease-refresh">查看租约表</button>
        </div>
      </div>
    </article>

    <article class="card" id="card-lock">
      <div class="card-head"><h3>分布式锁</h3><span class="kicker">fencing lock</span></div>
      <div class="card-body">
        <div class="kv"><span>当前持有者</span><b id="lock-owner">无人持有</b></div>
        <div class="kv"><span>fencing token</span><b id="lock-fencing">—</b></div>
        <div class="kv"><span>已授予 / 冲突</span><b id="lock-stats">—</b></div>
        <div class="list" id="lock-acquires"></div>
        <div class="hint">多个节点同时争抢同一把锁：失败者进入等待队列，成功者拿到严格单调递增的 fencing token。</div>
        <div class="card-foot">
          <button id="btn-lock">跑 3 轮竞争</button>
          <button class="ghost" id="btn-lock-5">跑 5 轮</button>
        </div>
      </div>
    </article>

    <article class="card" id="card-consistency">
      <div class="card-head"><h3>一致性</h3><span class="kicker">read-your-write</span></div>
      <div class="card-body">
        <div class="kv"><span>leader</span><b id="consistency-leader">—</b></div>
        <label class="field">Key <input id="consistency-key" value="demo05:checkpoint"></label>
        <label class="field">Value <input id="consistency-value" value="web-hello"></label>
        <div class="split">
          <button id="btn-write">写 leader</button>
          <button id="btn-sync">全量同步</button>
        </div>
        <div class="split">
          <label class="field">从节点读
            <select id="consistency-node"></select>
          </label>
          <button id="btn-read" style="align-self:end">读取</button>
        </div>
        <div class="hint" id="consistency-result">写入后会自动从 follower 读回，验证「读己之写」。</div>
        <div class="list" id="consistency-list"></div>
      </div>
    </article>

    <article class="card" id="card-fault">
      <div class="card-head"><h3>故障注入</h3><span class="kicker">fault injection</span></div>
      <div class="card-body">
        <div class="kv"><span>最近故障切换</span><b id="fault-failover">—</b></div>
        <div class="kv"><span>最近分区恢复</span><b id="fault-partition">—</b></div>
        <div class="kv"><span>最近租约过期</span><b id="fault-expiry">—</b></div>
        <label class="field">目标节点
          <select id="fault-node"></select>
        </label>
        <div class="split">
          <button class="danger" id="btn-partition-on">断网（分区）</button>
          <button id="btn-partition-off">恢复网络</button>
        </div>
        <div class="split">
          <button id="btn-restart">重启节点</button>
          <button class="ghost" id="btn-fault-sync">同步</button>
        </div>
        <div class="hint">分区 = 关闭 socket + 停止续约；重启 = 新 socket + 重新加入选举（排在候选队列末尾）。</div>
        <div class="card-foot">
          <button class="danger" id="btn-fault-inject">⚡ 一键故障注入：kill leader → 观察重选</button>
        </div>
      </div>
    </article>

    <article class="card" id="card-scenario">
      <div class="card-head"><h3>一键场景</h3><span class="kicker">scenario runner</span></div>
      <div class="card-body">
        <div class="progress"><i id="scenario-bar"></i></div>
        <div class="kv"><span>状态</span><b id="scenario-phase">idle</b></div>
        <div class="kv"><span>进度</span><b id="scenario-progress">0/8</b></div>
        <div class="hint" id="scenario-detail">点击顶部「一键跑全部场景」依次执行：集群自检 → 选主切换 → 租约过期 → 锁竞争 → 读己之写 → 重启恢复 → 网络分区。</div>
        <div class="steps" id="scenario-steps"></div>
        <div class="card-foot">
          <button class="primary" id="btn-scenario-2">▶ 跑全部</button>
        </div>
      </div>
    </article>
  </section>

  <section class="panel">
    <div class="panel-head">
      <h2>实时事件日志</h2>
      <p>500ms 刷新 · 最近 100 条 · 选主 / 租约 / 锁 / 一致性 / 故障</p>
      <button class="ghost" id="btn-export-events" title="把当前事件流导出为 JSON 文件">导出 JSON</button>
    </div>
    <div class="panel-body">
      <div class="events" id="events">
        <div class="ev info"><span class="ts">—</span><span class="lv">info</span><span class="cat">system</span><span class="msg">等待第一条事件…</span></div>
      </div>
    </div>
  </section>

  <div class="foot">
    <span>Go2Cpp demo 05 · 端口 30305 · 复用 src/distributed（Coordinator / Election / Lock / Registry / MetadataStore / Transport）</span>
    <span id="foot-stats">—</span>
  </div>
</main>

<div class="toast" id="toast"></div>

<script>
(function(){
  "use strict";
  var ROOT = location.pathname.endsWith("/") ? location.pathname : location.pathname + "/";
  var $ = function(id){ return document.getElementById(id); };
  var state = { data: null, fail: 0, busy: false };

  function fmtMs(v){
    if (v === null || v === undefined || v < 0) return "—";
    if (v >= 10000) return (v/1000).toFixed(1) + "s";
    return String(v);
  }
  function fmtUptime(ms){
    if (!ms) return "0s";
    var s = Math.floor(ms/1000);
    var m = Math.floor(s/60); s %= 60;
    var h = Math.floor(m/60); m %= 60;
    return (h>0 ? h+"h " : "") + (m>0 ? m+"m " : "") + s + "s";
  }
  function el(tag, cls, text){
    var node = document.createElement(tag);
    if (cls) node.className = cls;
    if (text !== undefined && text !== null) node.textContent = String(text);
    return node;
  }
  function toast(message, isError){
    var box = $("toast");
    var item = el("div", "item" + (isError ? " err" : ""), message);
    box.appendChild(item);
    setTimeout(function(){ item.remove(); }, 5200);
  }
  function setConn(ok, text){
    var badge = $("conn-badge");
    badge.className = "badge " + (ok ? "ok" : "err");
    $("conn-text").textContent = text;
    $("offline-banner").className = "offline-banner" + (ok ? "" : " show");
  }
  async function api(path, method){
    var response = await fetch(ROOT + path, {method: method || "GET", cache: "no-store"});
    var text = await response.text();
    var data;
    try { data = JSON.parse(text); }
    catch (error) { throw new Error("非 JSON 响应: " + text.slice(0, 100)); }
    if (!response.ok || data.ok === false) {
      throw new Error((data.error || ("HTTP " + response.status)) + (data.detail ? " — " + data.detail : ""));
    }
    return data;
  }
  async function act(path, message){
    if (state.busy) { toast("上一个动作还没结束", true); return; }
    state.busy = true;
    try {
      await api(path, "POST");
      toast(message + " 成功");
      await refresh();
    } catch (error) {
      toast(message + " 失败: " + error.message, true);
    } finally {
      state.busy = false;
    }
  }
  function optionList(select, nodes, includeAll){
    if (!Array.isArray(nodes)) return;
    var current = select.value;
    select.textContent = "";
    if (includeAll) {
      var all = el("option", null, "（leader）");
      all.value = "";
      select.appendChild(all);
    }
    nodes.forEach(function(node){
      var option = el("option", null, node.id + " · " + node.role);
      option.value = node.id;
      select.appendChild(option);
    });
    if (current) select.value = current;
  }
  function renderNodes(nodes, leader){
    var box = $("topology");
    box.textContent = "";
    (nodes || []).forEach(function(node){
      var card = el("div", "node");
      if (node.id === leader) card.classList.add("leader");
      if (node.phase === "crashed" || node.phase === "stopped") card.classList.add("down");
      if (node.phase === "partitioned") card.classList.add("partitioned");

      var top = el("div", "node-top");
      top.appendChild(el("div", "node-id", node.label || node.id));
      top.appendChild(el("div", "node-role", node.role || node.phase));
      card.appendChild(top);
      card.appendChild(el("div", "node-endpoint", node.endpoint + " · " + node.phase));

      var rows = [
        ["lease", node.lease || "0"],
        ["remaining", fmtMs(node.lease_remaining_ms) + " ms"],
        ["renews", node.renews],
        ["lock", node.lock_state + (node.lock_wins ? " · " + node.lock_wins + "w" : "")]
      ];
      rows.forEach(function(pair){
        var row = el("div", "node-row");
        row.appendChild(el("span", null, pair[0]));
        row.appendChild(el("b", null, pair[1]));
        card.appendChild(row);
      });
      var bar = el("div", "bar");
      var fill = el("i");
      var pct = Math.max(0, Math.min(100, (node.lease_remaining_ms || 0) / 16));
      fill.style.width = pct + "%";
      bar.appendChild(fill);
      card.appendChild(bar);
      var foot = el("div", "node-foot");
      foot.appendChild(el("span", null, "epoch " + (node.epoch || 0)));
      foot.appendChild(el("span", null, node.connected ? "socket ok" : "socket closed"));
      card.appendChild(foot);
      box.appendChild(card);
    });
  }
  function renderLeases(data){
    var leases = data.leases || [];
    $("lease-count").textContent = leases.length;
    $("lease-expired-total").textContent = (data.coordinator && data.coordinator.expired_total) || 0;
    var list = $("lease-list");
    list.textContent = "";
    var shown = leases.slice(0, 10);
    if (!shown.length) {
      list.appendChild(el("div", "row-item", "当前没有有效租约"));
      return;
    }
    shown.forEach(function(lease){
      var row = el("div", "row-item");
      var left = el("div", "left");
      var tag = el("span", "tag " + lease.kind, lease.kind);
      left.appendChild(tag);
      left.appendChild(document.createTextNode(" " + lease.name + (lease.instance ? " · " + lease.instance : "")));
      var right = el("div", "right mono", fmtMs(lease.remaining_ms) + " ms");
      row.appendChild(left);
      row.appendChild(right);
      list.appendChild(row);
    });
  }
  function renderLocks(data){
    var lock = (data.locks || [])[0];
    $("lock-owner").textContent = lock ? lock.owner : "无人持有";
    $("lock-fencing").textContent = lock ? lock.fencing : "—";
    $("lock-stats").textContent = (data.counters ? data.counters.lock_grants : 0) +
      " / " + (data.counters ? data.counters.lock_conflicts : 0);
    var list = $("lock-acquires");
    list.textContent = "";
    var records = (data.acquires || []).slice(-8).reverse();
    if (!records.length) {
      list.appendChild(el("div", "row-item", "还没有锁授予记录，点「跑 3 轮竞争」"));
      return;
    }
    records.forEach(function(record){
      var row = el("div", "row-item");
      row.appendChild(el("div", "left", "#" + record.seq + " " + record.node +
        "（等待 " + record.waited_ms + "ms）"));
      row.appendChild(el("div", "right mono", "fencing " + record.fencing));
      list.appendChild(row);
    });
  }
  function renderConsistency(data){
    $("consistency-leader").textContent = data.leader || "—";
    var list = $("consistency-list");
    list.textContent = "";
    var records = (data.consistency || []).slice(-6).reverse();
    if (!records.length) {
      list.appendChild(el("div", "row-item", "还没有一致性记录"));
      return;
    }
    records.forEach(function(record){
      var row = el("div", "row-item");
      var text = record.op + " " + record.key;
      if (record.op === "read") text += " @ " + record.node;
      if (record.op === "write") text += " = " + record.value;
      row.appendChild(el("div", "left", text));
      var right = record.op === "write"
        ? (record.read_back ? "读己之写 ✓" : "读回失败 ✗")
        : ("rev " + record.revision);
      row.appendChild(el("div", "right mono", right));
      list.appendChild(row);
    });
  }
  function renderScenario(scenario, counters){
    var steps = scenario.steps || [];
    var total = scenario.step_total || steps.length || 8;
    var done = 0;
    steps.forEach(function(step){ if (step.status === "ok" || step.status === "failed") done++; });
    $("scenario-bar").style.width = (total ? Math.min(100, done * 100 / total) : 0) + "%";
    $("scenario-phase").textContent = scenario.phase || "idle";
    $("scenario-progress").textContent = done + "/" + total;
    $("scenario-detail").textContent = scenario.detail || "";
    $("stat-scenario").textContent = done + "/" + total;
    var box = $("scenario-steps");
    box.textContent = "";
    steps.forEach(function(step, index){
      var row = el("div", "step " + (step.status || "pending"));
      row.appendChild(el("span", "idx", String(index + 1).padStart(2, "0")));
      var body = el("div", "body");
      body.appendChild(el("div", "title", step.title));
      if (step.detail) body.appendChild(el("div", "detail", step.detail));
      row.appendChild(body);
      box.appendChild(row);
    });
  }
  function svgEl(tag, attrs, text){
    var node = document.createElementNS("http://www.w3.org/2000/svg", tag);
    Object.keys(attrs || {}).forEach(function(key){ node.setAttribute(key, attrs[key]); });
    if (text !== undefined && text !== null) node.textContent = String(text);
    return node;
  }
  function renderTopologySvg(nodes, leader, epoch){
    var svg = $("topology-svg");
    if (!svg) return;
    svg.textContent = "";
    var list = nodes || [];
    if (!list.length) return;
    var cx = 500, cy = 145, rx = 330, ry = 84;
    svg.appendChild(svgEl("ellipse", {cx:cx, cy:cy, rx:rx, ry:ry, "class":"ring"}));
    var followers = list.filter(function(n){ return n.id !== leader; });
    var positions = {};
    followers.forEach(function(n, index){
      var angle = -Math.PI/2 + (index + 1) * (2*Math.PI/(followers.length + 1));
      positions[n.id] = {x: cx + rx*Math.cos(angle), y: cy + ry*Math.sin(angle)};
    });
    var leaderNode = null;
    list.forEach(function(n){
      if (n.id === leader) { leaderNode = n; positions[n.id] = {x:cx, y:cy}; }
    });
    if (leaderNode) {
      followers.forEach(function(n){
        var p = positions[n.id];
        if (!p) return;
        var bad = n.phase === "crashed" || n.phase === "stopped" || n.phase === "partitioned";
        svg.appendChild(svgEl("line", {
          x1:cx, y1:cy, x2:p.x, y2:p.y, "class":"link " + (bad ? "bad" : "ok")
        }));
      });
    }
    list.forEach(function(n){
      var p = positions[n.id];
      if (!p) return;
      var isLeader = n.id === leader;
      var cls = "node-body" + (isLeader ? " leader" : "") +
        ((n.phase === "crashed" || n.phase === "stopped") ? " down"
          : (n.phase === "partitioned" ? " part" : ""));
      svg.appendChild(svgEl("circle", {cx:p.x, cy:p.y, r:(isLeader ? 58 : 42), "class":cls}));
      svg.appendChild(svgEl("text", {x:p.x, y:p.y - 4, "class":"nid"}, n.label || n.id));
      svg.appendChild(svgEl("text", {x:p.x, y:p.y + 14, "class":"nrole"},
        isLeader ? "LEADER" : (n.role || n.phase)));
      if (isLeader) {
        svg.appendChild(svgEl("text", {x:p.x, y:p.y + 32, "class":"nterm"}, "term " + (epoch || 0)));
      }
    });
    svg.appendChild(svgEl("text", {x:cx, y:258, "class":"cap"},
      "实线 = leader 复制链路 · 虚线 = 分区/宕机 · 中心节点 = 当前 leader（实时 term）"));
  }
  function exportEvents(){
    var data = state.data || {};
    var events = data.events || [];
    var payload = {
      exported_at: new Date().toISOString(),
      demo: "05-distributed",
      leader: data.leader || "",
      term: data.epoch || 0,
      node_count: (data.nodes || []).length,
      coordinator_port: data.coordinator_port || 0,
      uptime_ms: data.uptime_ms || 0,
      counters: data.counters || {},
      events: events
    };
    var blob = new Blob([JSON.stringify(payload, null, 2)], {type:"application/json"});
    var url = URL.createObjectURL(blob);
    var link = document.createElement("a");
    link.href = url;
    link.download = "demo05-events-" +
      new Date().toISOString().replace(/[:.]/g, "-") + ".json";
    document.body.appendChild(link);
    link.click();
    link.remove();
    setTimeout(function(){ URL.revokeObjectURL(url); }, 1000);
    toast("已导出 " + events.length + " 条事件（leader=" + (payload.leader || "—") +
      " term=" + payload.term + "）");
  }
  async function faultInject(){
    if (state.busy) { toast("上一个动作还没结束", true); return; }
    var oldLeader = (state.data && state.data.leader) || "";
    if (!oldLeader) { toast("当前没有 leader，无法注入", true); return; }
    state.busy = true;
    var started = performance.now();
    try {
      await api("api/actions/kill-leader", "POST");
      var fresh = null;
      var deadline = Date.now() + 12000;
      while (Date.now() < deadline) {
        await new Promise(function(resolve){ setTimeout(resolve, 150); });
        fresh = await api("api/snapshot");
        if (fresh.leader && fresh.leader !== oldLeader) break;
      }
      if (!fresh || !fresh.leader || fresh.leader === oldLeader) {
        throw new Error("12s 内没有选出新 leader");
      }
      await refresh();
      toast("故障注入完成：" + oldLeader + " → " + fresh.leader +
        "（" + Math.round(performance.now() - started) + "ms，term " + (fresh.epoch || 0) + "）");
    } catch (error) {
      toast("故障注入失败: " + error.message, true);
    } finally {
      state.busy = false;
    }
  }
  function renderEvents(events){
    var box = $("events");
    box.textContent = "";
    var list = (events || []).slice(-100);
    if (!list.length) {
      box.appendChild(el("div", "ev info", "暂无事件"));
      return;
    }
    list.forEach(function(event){
      var row = el("div", "ev " + (event.level || "info"));
      var time = new Date(event.at_ms || Date.now());
      row.appendChild(el("span", "ts", time.toLocaleTimeString("zh-CN", {hour12: false})));
      row.appendChild(el("span", "lv", event.level || "info"));
      row.appendChild(el("span", "cat", event.category || "-"));
      row.appendChild(el("span", "msg", event.message || ""));
      box.appendChild(row);
    });
    box.scrollTop = box.scrollHeight;
  }
  function render(data){
    state.data = data;
    var nodes = data.nodes || [];
    var leader = data.leader || "";
    var counters = data.counters || {};
    var coord = data.coordinator || {};

    $("hero-leader").textContent = leader || "（选举中）";
    $("hero-term").textContent = data.epoch || 0;
    $("hero-sub").textContent = leader
      ? "leader 持有租约，follower 每 300ms 续约"
      : "协调者正在从候选者中选出编号最小者";
    $("hero-pill-text").textContent = leader ? "集群可用" : "选举中";
    $("hero-pill").style.opacity = leader ? "1" : ".65";

    $("coord-badge").textContent = "协调者 :" + (data.coordinator_port || "—");
    $("uptime-badge").textContent = "uptime " + fmtUptime(data.uptime_ms);

    $("stat-nodes").textContent = nodes.length;
    $("stat-nodes-sub").textContent = nodes.filter(function(n){ return n.phase === "running"; }).length + " 正常 / " + nodes.length + " 总数";
    $("stat-leases").textContent = coord.active_leases || 0;
    $("stat-leases-sub").textContent = "服务 " + (coord.instances || 0) + " · 锁 " + (coord.locks || 0) + " · 候选 " + (coord.candidates || 0);
    $("stat-failover").innerHTML = "";
    $("stat-failover").appendChild(document.createTextNode(counters.last_failover_ms ? fmtMs(counters.last_failover_ms) : "—"));
    $("stat-failover").appendChild(el("small", null, "ms"));
    $("stat-failover-sub").textContent = "累计 " + (counters.failover_total || 0) + " 次";
    $("stat-locks").textContent = (counters.lock_grants || 0) + " / " + (counters.lock_conflicts || 0);
    $("stat-locks-sub").textContent = "本轮目标 " + (counters.lock_target || 0);
    $("stat-expiry").innerHTML = "";
    $("stat-expiry").appendChild(document.createTextNode(counters.last_lease_expiry_ms ? fmtMs(counters.last_lease_expiry_ms) : "—"));
    $("stat-expiry").appendChild(el("small", null, "ms"));
    $("stat-expiry-sub").textContent = "累计 " + (counters.lease_expiry_total || 0) + " 次过期";
    $("stat-partition").innerHTML = "";
    $("stat-partition").appendChild(document.createTextNode(counters.last_partition_recovery_ms ? fmtMs(counters.last_partition_recovery_ms) : "—"));
    $("stat-partition").appendChild(el("small", null, "ms"));
    $("stat-partition-sub").textContent = "累计 " + (counters.partition_total || 0) + " 次分区";
    $("stat-ryw").innerHTML = "";
    $("stat-ryw").appendChild(document.createTextNode(counters.last_read_your_write_ms ? fmtMs(counters.last_read_your_write_ms) : "—"));
    $("stat-ryw").appendChild(el("small", null, "ms"));
    $("stat-ryw-sub").textContent = "最近一次 leader 写 + follower 读";

    $("election-leader").textContent = leader || "—";
    $("election-epoch").textContent = data.epoch || 0;
    var candidates = (data.leases || []).filter(function(l){ return l.kind === "election"; });
    $("election-candidates").textContent = candidates.length;
    $("election-failover").textContent = counters.last_failover_ms ? fmtMs(counters.last_failover_ms) + " ms" : "— ms";
    $("election-total").textContent = counters.failover_total || 0;

    $("fault-failover").textContent = counters.last_failover_ms ? fmtMs(counters.last_failover_ms) + " ms" : "—";
    $("fault-partition").textContent = counters.last_partition_recovery_ms ? fmtMs(counters.last_partition_recovery_ms) + " ms" : "—";
    $("fault-expiry").textContent = counters.last_lease_expiry_ms ? fmtMs(counters.last_lease_expiry_ms) + " ms" : "—";

    renderNodes(nodes, leader);
    renderTopologySvg(nodes, leader, data.epoch || 0);
    renderLeases(data);
    renderLocks(data);
    renderConsistency(data);
    renderScenario(data.scenario || {}, counters);
    renderEvents(data.events || []);

    optionList($("lease-node"), nodes, false);
    optionList($("fault-node"), nodes, false);
    optionList($("consistency-node"), nodes, false);

    $("foot-stats").textContent = "节点 " + nodes.length + " · 协调者 " + (data.coordinator_port || "—") +
      " · 请求 " + (data.server_requests || 0) + " · 连接 " + (data.server_connections || 0);
  }

  async function refresh(){
    try {
      var data = await api("api/snapshot");
      render(data);
      state.fail = 0;
      setConn(true, "实时 · 500ms");
    } catch (error) {
      state.fail++;
      if (state.fail >= 2) setConn(false, "离线: " + error.message);
    }
  }

  $("btn-kill").addEventListener("click", function(){ act("api/actions/kill-leader", "Kill leader"); });
  $("btn-fault-inject").addEventListener("click", faultInject);
  $("btn-export-events").addEventListener("click", exportEvents);
  $("btn-reset").addEventListener("click", function(){
    if (!confirm("重置会停止并重建集群、清空全部记录，继续？")) return;
    act("api/reset", "重置已开始（后台重建中）");
  });
  $("btn-scenario").addEventListener("click", function(){ act("api/actions/scenario", "一键场景"); });
  $("btn-scenario-2").addEventListener("click", function(){ act("api/actions/scenario", "一键场景"); });
  $("btn-lease").addEventListener("click", function(){
    var node = $("lease-node").value;
    var paused = $("lease-action").value;
    act("api/actions/lease?node=" + encodeURIComponent(node) + "&paused=" + paused, "租约操作");
  });
  $("btn-lease-refresh").addEventListener("click", refresh);
  $("btn-lock").addEventListener("click", function(){ act("api/actions/lock?rounds=3", "锁竞争 3 轮"); });
  $("btn-lock-5").addEventListener("click", function(){ act("api/actions/lock?rounds=5", "锁竞争 5 轮"); });
  $("btn-write").addEventListener("click", function(){
    var key = $("consistency-key").value.trim();
    var value = $("consistency-value").value.trim();
    if (!key || !value) { toast("key 和 value 都不能为空", true); return; }
    act("api/actions/write?key=" + encodeURIComponent(key) + "&value=" + encodeURIComponent(value), "写 leader");
  });
  $("btn-read").addEventListener("click", function(){
    var node = $("consistency-node").value;
    var key = $("consistency-key").value.trim();
    if (!key) { toast("key 不能为空", true); return; }
    act("api/actions/read?node=" + encodeURIComponent(node) + "&key=" + encodeURIComponent(key), "从 " + node + " 读");
  });
  $("btn-sync").addEventListener("click", function(){ act("api/actions/sync", "全量同步"); });
  $("btn-fault-sync").addEventListener("click", function(){ act("api/actions/sync", "全量同步"); });
  $("btn-partition-on").addEventListener("click", function(){
    var node = $("fault-node").value;
    act("api/actions/partition?node=" + encodeURIComponent(node) + "&on=1", "断网");
  });
  $("btn-partition-off").addEventListener("click", function(){
    var node = $("fault-node").value;
    act("api/actions/partition?node=" + encodeURIComponent(node) + "&on=0", "恢复网络");
  });
  $("btn-restart").addEventListener("click", function(){
    var node = $("fault-node").value;
    act("api/actions/restart?node=" + encodeURIComponent(node), "重启节点");
  });

  setInterval(refresh, 500);
  refresh();
})();
</script>
</body>
</html>
)HTML";

} // namespace demo05
