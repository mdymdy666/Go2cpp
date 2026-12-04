/**
 * @file dashboard.hpp
 * @brief demo01 的暗色仪表盘（内联 HTML/CSS/JS，零外部依赖）。
 *
 * ## 设计约束
 *
 * - **相对路径**：所有请求都用 `./api/...`（基于当前 `location.pathname`），
 *   这样公网反代到 `/demo/01/` 时无需改前端；
 * - **500ms 自刷新**：`setInterval(tick, 500)`，与后端采样同频；
 * - **不白屏**：首帧先渲染静态骨架，数据到达后只改文本与 canvas；请求失败
 *   显示「离线」并保留上一帧，不清空 DOM；
 * - **6 个模块卡片**：调度 / 纤维 / 锁 / 条件变量 / 通道 / 对照；
 * - 颜色语义：蓝=GMP、紫=bento、绿=正常、红=失败/停摆、黄=警告。
 */
#pragma once

#include <string_view>

namespace demo01 {

/// @brief 内联仪表盘（约 30KB）。
inline constexpr std::string_view kDashboardHtml = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Go2Cpp · GMP 全家桶 · demo 01</title>
<style>
:root{
  --bg:#070b12; --panel:#0d1420; --panel2:#111a29; --line:#1f2b3d;
  --text:#dbe6f5; --muted:#7d8da6; --dim:#4c5b73;
  --blue:#4cc2ff; --violet:#a78bfa; --green:#3ddc97; --red:#ff6b81;
  --amber:#ffc857; --pink:#f472b6;
}
*{box-sizing:border-box}
html,body{margin:0;padding:0;background:
  radial-gradient(1200px 600px at 15% -10%,#102338 0%,transparent 60%),
  radial-gradient(900px 500px at 95% 0%,#1a1430 0%,transparent 55%),var(--bg);
  color:var(--text);font:13px/1.5 "SF Mono",Menlo,Consolas,"Noto Sans Mono CJK SC",monospace;
  min-height:100vh}
a{color:var(--blue)}
.wrap{max-width:1440px;margin:0 auto;padding:20px 22px 36px}
header{display:flex;align-items:center;gap:16px;flex-wrap:wrap;margin-bottom:14px}
h1{font-size:19px;margin:0;letter-spacing:.4px;font-weight:650}
h1 b{color:var(--blue)} h1 i{color:var(--violet);font-style:normal}
.sub{color:var(--muted);font-size:11.5px}
.pills{display:flex;gap:8px;flex-wrap:wrap;margin-left:auto;align-items:center}
.pill{background:#0e1826;border:1px solid var(--line);border-radius:999px;
  padding:3px 10px;font-size:11.5px;color:var(--muted);white-space:nowrap}
.pill b{color:var(--text);font-weight:600}
.dot{width:7px;height:7px;border-radius:50%;background:var(--green);
  display:inline-block;margin-right:6px;box-shadow:0 0 10px var(--green)}
.dot.bad{background:var(--red);box-shadow:0 0 10px var(--red)}
.dot.warn{background:var(--amber);box-shadow:0 0 10px var(--amber)}
nav{display:flex;gap:8px;flex-wrap:wrap;margin:6px 0 18px}
nav button{background:#0d1624;border:1px solid var(--line);color:var(--text);
  border-radius:8px;padding:7px 12px;font:inherit;font-size:11.5px;cursor:pointer;
  transition:.15s}
nav button:hover{border-color:#2f4a6b;background:#122033}
nav button.primary{background:#0f2c44;border-color:#1d5a86;color:#bfe9ff}
nav button.violet{background:#1b1633;border-color:#4a3a7a;color:#ddd0ff}
nav button.ghost{color:var(--muted)}
nav button:active{transform:translateY(1px)}
.grid{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:14px}
@media(max-width:1180px){.grid{grid-template-columns:repeat(2,minmax(0,1fr))}}
@media(max-width:760px){.grid{grid-template-columns:1fr}}
.card{background:linear-gradient(180deg,var(--panel2),var(--panel));
  border:1px solid var(--line);border-radius:12px;padding:14px 14px 12px;
  position:relative;overflow:hidden;min-height:186px}
.card:before{content:"";position:absolute;inset:0 0 auto 0;height:1px;
  background:linear-gradient(90deg,transparent,var(--blue),transparent);opacity:.55}
.card.v:before{background:linear-gradient(90deg,transparent,var(--violet),transparent)}
.card h2{font-size:12px;margin:0 0 2px;letter-spacing:.6px;color:var(--muted);
  text-transform:uppercase;font-weight:600;display:flex;align-items:center;gap:8px}
.card h2 span.tag{font-size:10px;padding:1px 6px;border-radius:5px;background:#12243a;
  color:var(--blue);text-transform:none;letter-spacing:0}
.card.v h2 span.tag{background:#211a3d;color:var(--violet)}
.card .hint{color:var(--dim);font-size:10.5px;margin-bottom:8px;min-height:15px}
.nums{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:6px;margin:8px 0 6px}
.nums.two{grid-template-columns:repeat(2,minmax(0,1fr))}
.k{color:var(--muted);font-size:10.5px}
.v{font-size:17px;font-weight:650;letter-spacing:.2px;font-variant-numeric:tabular-nums}
.v.small{font-size:14px}
.v.blue{color:var(--blue)} .v.violet{color:var(--violet)} .v.green{color:var(--green)}
.v.red{color:var(--red)} .v.amber{color:var(--amber)}
.rowbtns{display:flex;gap:6px;flex-wrap:wrap;margin-top:8px}
.rowbtns button{background:#0c1929;border:1px solid #223551;color:var(--text);
  border-radius:7px;padding:5px 9px;font:inherit;font-size:11px;cursor:pointer}
.rowbtns button:hover{background:#12283d;border-color:#2f5678}
.rowbtns button.blue{border-color:#1d5a86;background:#0f2c44;color:#bfe9ff}
.rowbtns button.violet{border-color:#4a3a7a;background:#1b1633;color:#ddd0ff}
.rowbtns button.danger{border-color:#6b2434;background:#2a1019;color:#ffb3c0}
.status{font-size:10.5px;color:var(--dim);margin-top:6px;min-height:14px;
  overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
canvas{display:block;width:100%;height:86px;margin-top:4px}
.panel{background:linear-gradient(180deg,#0e1727,#0b1220);border:1px solid var(--line);
  border-radius:12px;padding:14px;margin-top:14px}
.panel h3{font-size:12px;margin:0 0 10px;color:var(--muted);letter-spacing:.6px;
  text-transform:uppercase;font-weight:600;display:flex;gap:10px;align-items:center}
.panel h3 small{color:var(--dim);font-size:10.5px;text-transform:none;letter-spacing:0}
table{width:100%;border-collapse:collapse;font-size:11.5px}
th,td{text-align:left;padding:5px 7px;border-bottom:1px solid #162133;white-space:nowrap}
th{color:var(--muted);font-weight:600;font-size:10.5px;text-transform:uppercase}
td.num{text-align:right;font-variant-numeric:tabular-nums}
td.blue{color:var(--blue)} td.violet{color:var(--violet)} td.green{color:var(--green)}
td.red{color:var(--red)} td.amber{color:var(--amber)}
.empty{color:var(--dim);text-align:center;padding:14px 0}
.two-col{display:grid;grid-template-columns:1.1fr .9fr;gap:14px}
@media(max-width:1000px){.two-col{grid-template-columns:1fr}}
.chips{display:flex;gap:6px;flex-wrap:wrap;margin-bottom:8px}
.chip{font-size:10.5px;padding:2px 8px;border-radius:999px;border:1px solid var(--line);
  background:#0c1624;color:var(--muted)}
.chip.ok{color:var(--green);border-color:#1c4a38}
.chip.bad{color:var(--red);border-color:#5a2230}
.chip.warn{color:var(--amber);border-color:#57441b}
.big-curve{height:150px}
.foot{margin-top:18px;color:var(--dim);font-size:10.5px;line-height:1.8}
code{background:#0c1726;border:1px solid #1b2a3f;border-radius:4px;padding:0 4px;color:#9ecbff}
.verdict{font-size:11.5px;color:var(--muted);line-height:1.7;margin-top:6px;
  max-height:96px;overflow:auto}
.verdict b{color:var(--amber)}
.src{margin:2px 0 7px;color:var(--dim);font:10px/1.5 ui-monospace,monospace;border-left:2px solid #223551;padding-left:7px}
.src b{color:#7fb6dd;font-weight:500}
.panel h3 .curvebtns{margin-left:auto;display:flex;gap:6px}
.panel h3 button{background:#0d1624;border:1px solid var(--line);color:var(--text);border-radius:6px;padding:2px 8px;font:inherit;font-size:10.5px;cursor:pointer;text-transform:none;letter-spacing:0}
.panel h3 button:hover{border-color:#2f4a6b;background:#122033}
.panel h3 button.warn{color:var(--amber);border-color:#57441b}
.errbox{border:1px solid #6b2434;background:#2a1019;color:#ffb3c0;border-radius:8px;padding:8px 10px;margin:6px 0;font:11px/1.6 ui-monospace,monospace;white-space:pre-wrap}
.errbox b{color:#ff7b95}
.scen td.win{font-weight:700;color:var(--green)}
.scen td.left{color:var(--blue)} .scen td.right{color:var(--violet)}
</style>
</head>
<body>
<div class="wrap">
<header>
  <div>
    <h1>Go2Cpp <b>GMP</b> 全家桶 <span style="color:var(--dim)">/</span> <i>demo 01</i></h1>
    <div class="sub">调度器 · Fiber · 并发原语 · 锁对照 · GMP vs bento · 30201 基座实例只读对照 · 每 500ms 自刷新</div>
  </div>
  <div class="pills">
    <span class="pill"><span class="dot" id="dot"></span><b id="conn">连接中</b></span>
    <span class="pill">P <b id="p-count">-</b> · M <b id="m-count">-</b> · G <b id="g-count">-</b></span>
    <span class="pill">CPU <b id="cpu-count">-</b> · 线程 <b id="thread-count">-</b></span>
    <span class="pill">RSS <b id="rss">-</b></span>
    <span class="pill">端口 <b id="port">30301</b> · 运行 <b id="uptime">-</b></span>
    <span class="pill" id="clock">--:--:--</span>
  </div>
</header>

<nav>
  <button class="primary" onclick="act('POST','./api/scheduler/work?n=2000')">＋2000 微任务</button>
  <button class="primary" onclick="act('POST','./api/spawn?n=100&ms=20')">＋100 Fiber(sleep 20ms)</button>
  <button class="primary" onclick="act('POST','./api/park?n=200&ms=80')">＋200 park(80ms)</button>
  <button class="violet" onclick="act('POST','./api/fiber?n=1000&mode=io&sleep=5&work=2000')">Fiber 1000 并发</button>
  <button class="violet" onclick="act('POST','./api/fiber?n=10000&mode=io&sleep=3&work=1000')">Fiber 10000 并发</button>
  <button onclick="act('POST','./api/primitive?key=mutex&n=5000&concurrency=8')">Mutex 压测</button>
  <button onclick="act('POST','./api/primitive?key=condvar&n=3000&concurrency=6')">CondVar 压测</button>
  <button onclick="act('POST','./api/primitive?key=channel&n=5000&concurrency=8')">Channel 压测</button>
  <button onclick="act('POST','./api/primitive?key=future&n=2000&concurrency=8')">Future 压测</button>
  <button onclick="act('POST','./api/preset')">一键压测 5 场景</button>
  <button class="violet" onclick="act('POST','./api/allscenarios')">一键全场景对照</button>
  <button onclick="act('POST','./api/lockcompare?n=2000&concurrency=8')">sync vs std::mutex</button>
  <button class="violet" onclick="act('POST','./api/bench?conc=16&n=96&kind=io&ms=20&work=20000')">GMP vs bento (io)</button>
  <button class="violet" onclick="act('POST','./api/bench?conc=16&n=96&kind=work&ms=0&work=50000')">GMP vs bento (work)</button>
  <button class="ghost" onclick="act('POST','./api/reset')">清零计数</button>
</nav>

<div class="grid">
  <!-- 1. 调度器 -->
  <div class="card">
    <h2>① 调度器 GMP <span class="tag">/debug/scheduler</span></h2>
    <div class="hint">P/M/G 实时状态、runqueue、steal、park/wake、sysmon</div>
    <div class="src">来源：<b>src/scheduler_probe.cpp:426</b> DebugSchedulerJson → <b>include/go2cpp/concurrency/scheduler/scheduler.hpp:1000</b> Scheduler；事件：<b>src/scheduler_probe.cpp:35</b> DemoObserver::OnEvent</div>
    <div class="nums">
      <div><div class="k">runnable</div><div class="v blue" id="sched-runnable">0</div></div>
      <div><div class="k">fibers_alive</div><div class="v" id="sched-fibers">0</div></div>
      <div><div class="k">steal 占比</div><div class="v small" id="sched-steal">0%</div></div>
    </div>
    <div class="nums two">
      <div><div class="k">park 累计</div><div class="v small" id="sched-park">0</div></div>
      <div><div class="k">task_runs</div><div class="v small" id="sched-runs">0</div></div>
      <div><div class="k">sysmon 脱管 M</div><div class="v small" id="sched-detached">0</div></div>
      <div><div class="k">长系统调用</div><div class="v small" id="sched-longsys">0</div></div>
    </div>
    <canvas id="cv-sched" width="560" height="172"></canvas>
    <div class="status" id="sched-note">P 状态：等待数据…</div>
  </div>

  <!-- 2. 纤维 -->
  <div class="card v">
    <h2>② Fiber 实验 <span class="tag">理论串行 vs 实际</span></h2>
    <div class="hint">spawn 100 / 1,000 / 10,000；同步写法异步执行</div>
    <div class="src">来源：<b>src/fiber_lab.cpp:161</b> scheduler_.spawn → <b>include/go2cpp/concurrency/fiber.hpp:283</b> Fiber；汇合：<b>include/go2cpp/sync.hpp:509</b> WaitGroup</div>
    <div class="nums">
      <div><div class="k">完成</div><div class="v violet" id="fiber-done">0</div></div>
      <div><div class="k">墙钟</div><div class="v small" id="fiber-wall">-</div></div>
      <div><div class="k">加速比</div><div class="v green" id="fiber-speedup">-</div></div>
    </div>
    <div class="nums two">
      <div><div class="k">理论串行</div><div class="v small" id="fiber-serial">-</div></div>
      <div><div class="k">spawn 耗时</div><div class="v small" id="fiber-spawn">-</div></div>
    </div>
    <canvas id="cv-fiber" width="560" height="172"></canvas>
    <div class="status" id="fiber-note">尚未运行</div>
  </div>

  <!-- 3. 锁 -->
  <div class="card">
    <h2>③ sync::Mutex <span class="tag">fiber-aware</span></h2>
    <div class="hint">争用、等待时间、超时；对比 std::mutex 阻塞 M</div>
    <div class="src">来源：<b>src/primitives_lab.cpp:77</b> Mutex::LockFor → <b>include/go2cpp/sync.hpp:294</b> Mutex（等待时 park G）</div>
    <div class="nums">
      <div><div class="k">ops</div><div class="v blue" id="mutex-ops">0</div></div>
      <div><div class="k">ops/s</div><div class="v small" id="mutex-rate">0</div></div>
      <div><div class="k">平均等待</div><div class="v small" id="mutex-avg">0 ms</div></div>
    </div>
    <div class="nums two">
      <div><div class="k">最大等待</div><div class="v small" id="mutex-max">0 ms</div></div>
      <div><div class="k">超时</div><div class="v small amber" id="mutex-to">0</div></div>
    </div>
    <canvas id="cv-mutex" width="560" height="172"></canvas>
    <div class="status" id="mutex-note">空闲</div>
  </div>

  <!-- 4. 条件变量 -->
  <div class="card">
    <h2>④ ConditionVariable <span class="tag">生产/消费</span></h2>
    <div class="hint">有界队列：1 生产者 + N 消费者，wait/notify 走 park</div>
    <div class="src">来源：<b>src/primitives_lab.cpp:154</b> ConditionVariable → <b>include/go2cpp/sync.hpp:449</b> ConditionVariable</div>
    <div class="nums">
      <div><div class="k">ops</div><div class="v blue" id="condvar-ops">0</div></div>
      <div><div class="k">ops/s</div><div class="v small" id="condvar-rate">0</div></div>
      <div><div class="k">平均等待</div><div class="v small" id="condvar-avg">0 ms</div></div>
    </div>
    <div class="nums two">
      <div><div class="k">最大等待</div><div class="v small" id="condvar-max">0 ms</div></div>
      <div><div class="k">超时</div><div class="v small amber" id="condvar-to">0</div></div>
    </div>
    <canvas id="cv-condvar" width="560" height="172"></canvas>
    <div class="status" id="condvar-note">空闲</div>
  </div>

  <!-- 5. 通道 -->
  <div class="card">
    <h2>⑤ Channel / Future <span class="tag">有界管道 + 依赖链</span></h2>
    <div class="hint">Channel 容量 64；Future 三级 Promise 依赖</div>
    <div class="src">来源：<b>src/primitives_lab.cpp:250</b> MakeChannel → <b>include/go2cpp/concurrency/channel_data_plane.hpp:666</b> Channel；Future：<b>src/primitives_lab.cpp:323</b> → <b>include/go2cpp/concurrency/future.hpp:1345</b> MakePromise</div>
    <div class="nums">
      <div><div class="k">Channel ops</div><div class="v blue" id="channel-ops">0</div></div>
      <div><div class="k">ops/s</div><div class="v small" id="channel-rate">0</div></div>
      <div><div class="k">Future ops</div><div class="v violet" id="future-ops">0</div></div>
    </div>
    <div class="nums two">
      <div><div class="k">Channel 等待</div><div class="v small" id="channel-avg">0 ms</div></div>
      <div><div class="k">Future 等待</div><div class="v small" id="future-avg">0 ms</div></div>
    </div>
    <canvas id="cv-chan" width="560" height="172"></canvas>
    <div class="status" id="chan-note">空闲</div>
  </div>

  <!-- 6. 对照 -->
  <div class="card v">
    <h2>⑥ 双对照 <span class="tag">std::mutex + bento</span></h2>
    <div class="hint">同负载 sync vs std；同端点 GMP vs bento HTTP</div>
    <div class="src">来源：<b>src/lock_compare.cpp:165</b> sync::Mutex / <b>:186</b> std::mutex；<b>src/runtime_bench.cpp:199</b> http::Client → <b>include/go2cpp/network/http.hpp:487</b>；bento：<b>include/go2cpp/bento/net/http_server.hpp</b></div>
    <div class="nums">
      <div><div class="k">sync P50</div><div class="v small blue" id="cmp-sync-p50">-</div></div>
      <div><div class="k">std P50</div><div class="v small amber" id="cmp-std-p50">-</div></div>
      <div><div class="k">std 停摆</div><div class="v small red" id="cmp-leak">-</div></div>
    </div>
    <div class="nums three">
      <div><div class="k">GMP P50</div><div class="v small blue" id="bench-gmp">-</div></div>
      <div><div class="k">bento P50</div><div class="v small violet" id="bench-bento">-</div></div>
      <div><div class="k">GMP 吞吐</div><div class="v small green" id="bench-tp">-</div></div>
    </div>
    <canvas id="cv-bench" width="560" height="172"></canvas>
    <div class="status" id="cmp-note">尚未运行</div>
  </div>
</div>

<div class="panel" id="baseline-panel">
  <h3>基座实例 30201 <small>只读 /debug/scheduler + /debug/events · 与 30301 是不同进程</small>
    <span class="curvebtns"><button onclick="act('POST','./api/baseline')">立即采集</button></span></h3>
  <div class="status" id="baseline-status">等待 30201 数据…</div>
  <div class="errbox" id="baseline-error" hidden></div>
  <div class="nums three">
    <div><div class="k">外部 pid</div><div class="v small" id="bl-pid">-</div></div>
    <div><div class="k">P / M</div><div class="v small" id="bl-pm">-</div></div>
    <div><div class="k">runnable</div><div class="v blue" id="bl-runnable">-</div></div>
  </div>
  <div class="nums three">
    <div><div class="k">event seq</div><div class="v small" id="bl-seq">-</div></div>
    <div><div class="k">park / wake</div><div class="v small" id="bl-park">-</div></div>
    <div><div class="k">G created / completed</div><div class="v small" id="bl-g">-</div></div>
  </div>
  <div class="src" id="bl-prov">字段来源：pid/processor_count/runnable_total ← /debug/scheduler；
    event_seq_last/park_total ← /debug/events（src/baseline_probe.cpp:142 ProbeOnce）</div>
</div>

<div class="panel">
  <h3>一键全场景对照 <small>锁对照 + 双运行时对照 · 参数原样回显，可复算</small></h3>
  <div class="status" id="scen-status">未运行；点顶部「一键全场景对照」</div>
  <table class="scen">
    <thead><tr><th>场景</th><th>指标</th><th>左</th><th>右</th><th>单位</th><th>胜出</th><th>备注</th></tr></thead>
    <tbody id="tbl-scen"><tr><td colspan="7" class="empty">未运行</td></tr></tbody>
  </table>
  <div class="src">执行器：<b>src/all_scenarios.cpp:232</b> AllScenarios::Run；结果来自
    LockCompare::StatusJson / RuntimeBench::StatusJson 的真实 JSON</div>
</div>

<!-- 主曲线 -->
<div class="panel">
  <h3>实时曲线 <small>runnable / fibers_alive / park rate / sync::Mutex ops/s · 500ms 采样</small><span class="curvebtns"><button id="pause-btn" onclick="togglePause()">暂停</button><button onclick="clearCurves()">清空曲线</button></span></h3>
  <canvas id="cv-main" class="big-curve" width="1400" height="150"></canvas>
</div>

<div class="two-col">
  <div class="panel">
    <h3>Fiber 历史 <small>理论串行 → 实际并发</small></h3>
    <table>
      <thead><tr><th>时间</th><th>N</th><th>模式</th><th>理论串行</th><th>实际</th><th>加速</th></tr></thead>
      <tbody id="tbl-fiber"><tr><td colspan="6" class="empty">尚无实验</td></tr></tbody>
    </table>
  </div>
  <div class="panel">
    <h3>运行时对照历史 <small>GMP vs bento（同端点）</small></h3>
    <table>
      <thead><tr><th>时间</th><th>conc</th><th>n</th><th>GMP P50</th><th>bento P50</th><th>倍率</th></tr></thead>
      <tbody id="tbl-bench"><tr><td colspan="6" class="empty">尚无对照</td></tr></tbody>
    </table>
  </div>
</div>

<div class="two-col">
  <div class="panel">
    <h3>调度器 P / M <small>每 500ms 快照</small></h3>
    <div class="chips" id="p-chips"></div>
    <table>
      <thead><tr><th>M</th><th>状态</th><th>P</th><th>脱管</th><th>补充 M</th><th>长调用</th><th>亲和命中</th></tr></thead>
      <tbody id="tbl-m"><tr><td colspan="7" class="empty">等待数据</td></tr></tbody>
    </table>
    <div class="status" id="sysmon-note">sysmon：-</div>
  </div>
  <div class="panel">
    <h3>原语指标 <small>6 个原语实时值</small></h3>
    <table>
      <thead><tr><th>原语</th><th>ops</th><th>ops/s</th><th>平均等待</th><th>超时</th><th>状态</th></tr></thead>
      <tbody id="tbl-prim"><tr><td colspan="6" class="empty">等待数据</td></tr></tbody>
    </table>
    <div class="status" id="preset-note">一键压测：未运行</div>
  </div>
</div>

<div class="panel">
  <h3>最近调度事件 <small>SchedulerObserver 实时回调</small></h3>
  <div class="chips" id="event-chips"><span class="chip">等待事件…</span></div>
  <div class="verdict" id="verdict">说明：所有数字均来自基座公开只读接口；失败与停摆如实显示，不做美化。</div>
</div>

<div class="foot">
  端点：<code>GET /</code> · <code>GET /healthz</code> · <code>GET /api/snapshot</code> ·
  <code>GET /debug/scheduler</code> · <code>POST /api/fiber</code> ·
  <code>POST /api/primitive</code> · <code>POST /api/lockcompare</code> ·
  <code>POST /api/bench</code> · <code>POST /api/allscenarios</code> · <code>GET/POST /api/baseline</code><br>
  公网反代：<code>/demo/01/</code>（前端全部走相对路径，无需改配置）。停止：Ctrl-C 或
  <code>kill &lt;pid&gt;</code>。
</div>
</div>

<script>
'use strict';
window.addEventListener('error', ev => {
  const el = document.getElementById('verdict');
  if (el) el.innerHTML = '<b>JS 错误：</b>' + (ev.message || ev.type);
});
window.addEventListener('unhandledrejection', ev => {
  const el = document.getElementById('verdict');
  if (el) el.innerHTML = '<b>JS Promise 错误：</b>' + ((ev.reason && ev.reason.message) || ev.reason || 'unknown');
});
const BASE = (() => {
  let p = location.pathname;
  if (!p.endsWith('/')) p = p.substring(0, p.lastIndexOf('/') + 1);
  return p;
})();
const $ = id => document.getElementById(id);
const fmt = (v, d=1) => (v===null||v===undefined||!isFinite(v)) ? '-' : Number(v).toFixed(d);
const int = v => (v===null||v===undefined) ? '-' : Number(v).toLocaleString('en-US');
let lastData = null;
let lastEvents = [];
let timer = null;
let paused = false;

function setConn(ok, text){
  $('conn').textContent = text;
  $('dot').className = 'dot' + (ok ? '' : ' bad');
}

async function api(path, opts){
  const res = await fetch(path, Object.assign({cache:'no-store'}, opts||{}));
  if (!res.ok) throw new Error('HTTP ' + res.status);
  return await res.json();
}

async function act(method, path){
  try{
    setConn(true, '请求中');
    const data = await api(path, {method});
    let msg = data.note || data.error || data.message || '已接受';
    $('verdict').innerHTML = '操作 <b>' + path.replace('./api/','') + '</b> → ' + msg;
    setTimeout(tick, 120);
    setTimeout(tick, 700);
  }catch(e){
    setConn(false, '失败');
    $('verdict').innerHTML = '<b>请求失败：</b>' + e.message;
  }
}

/* ---------------- 曲线绘制 ---------------- */
function drawLines(canvas, series, opts){
  if (!canvas || paused) return;
  const ctx = canvas.getContext('2d');
  const W = canvas.width, H = canvas.height;
  ctx.clearRect(0,0,W,H);
  const pad = {l:8,r:8,t:10,b:12};
  const iw = W-pad.l-pad.r, ih = H-pad.t-pad.b;
  ctx.strokeStyle = '#162133'; ctx.lineWidth = 1;
  for(let i=0;i<=3;i++){
    const y = pad.t + ih*i/3;
    ctx.beginPath(); ctx.moveTo(pad.l,y); ctx.lineTo(W-pad.r,y); ctx.stroke();
  }
  let max = 1;
  series.forEach(s => (s.data||[]).forEach(v => { if(isFinite(v)) max = Math.max(max, v); }));
  const count = Math.max(2, Math.max.apply(null, series.map(s => (s.data||[]).length).concat([2])));
  series.forEach(s => {
    const data = (s.data||[]).filter(v => isFinite(v));
    if (data.length < 2) return;
    ctx.beginPath();
    ctx.lineWidth = s.width || 1.8;
    ctx.strokeStyle = s.color;
    const n = Math.max(count-1, 1);
    data.forEach((v,i) => {
      const x = pad.l + iw*(i + (count - data.length))/n;
      const y = pad.t + ih*(1 - Math.min(v,max)/max);
      if(i===0) ctx.moveTo(x,y); else ctx.lineTo(x,y);
    });
    ctx.stroke();
    const last = data[data.length-1];
    ctx.fillStyle = s.color;
    ctx.fillRect(W-pad.r-3, pad.t + ih*(1-Math.min(last,max)/max)-1.5, 3, 3);
  });
  ctx.fillStyle = '#5d6d85'; ctx.font = '10px monospace';
  ctx.fillText('max ' + fmt(max, max>10?0:1), pad.l+2, H-3);
  if(opts && opts.labels){
    let x = pad.l + 2;
    opts.labels.forEach(l => { ctx.fillStyle = l.color; ctx.fillText(l.name, x, 10); x += ctx.measureText(l.name).width + 12; });
  }
}

/* ---------------- 渲染 ---------------- */
function renderScheduler(s){
  s = s || {};
  const m = s.metrics || {}, e = s.events || {}, sy = s.sysmon || {};
  $('p-count').textContent = s.processor_count ?? '-';
  $('m-count').textContent = s.worker_count ?? '-';
  $('g-count').textContent = s.fibers_alive ?? '-';
  $('sched-runnable').textContent = int(s.runnable_total||0);
  $('sched-fibers').textContent = int(s.fibers_alive||0);
  $('sched-steal').textContent = fmt(s.steal_ratio_pct,2) + '%';
  $('sched-park').textContent = int(e.suspended||0);
  $('sched-runs').textContent = int(m.task_runs||0);
  $('sched-detached').textContent = int(sy.detached_machines||0);
  $('sched-longsys').textContent = int(sy.long_syscalls||0);
  const curves = s.curves || {};
  drawLines($('cv-sched'), [
    {data:curves.runnable||[], color:'#4cc2ff'},
    {data:curves.fibers_alive||[], color:'#a78bfa'},
    {data:curves.park_rate||[], color:'#3ddc97'}
  ], {labels:[{name:'runnable',color:'#4cc2ff'},{name:'G',color:'#a78bfa'},{name:'park/s',color:'#3ddc97'}]});
  const ps = (lastData && lastData.processors) || [];
  const running = ps.filter(p => p.state === 'Running').length;
  $('sched-note').textContent = 'P: ' + ps.map(p => p.id + ':' + p.state + '(' + p.queued + ')').join(' ') +
    ' · 运行中 P ' + running + '/' + ps.length + ' · 事件 started ' + (e.started||0) + ' completed ' + (e.completed||0);
  $('sysmon-note').textContent = 'sysmon：脱管 M ' + (sy.detached_machines||0) + ' · 长系统调用 ' + (sy.long_syscalls||0) +
    ' · 补充 M ' + (sy.replacement_machines||0) + ' · Blocking M ' + (sy.blocking_machines||0);
  const chips = $('p-chips'); chips.innerHTML = '';
  ps.forEach(p => {
    const el = document.createElement('span');
    el.className = 'chip ' + (p.state === 'Running' ? 'ok' : '');
    el.textContent = 'P' + p.id + ' ' + p.state + ' q=' + p.queued;
    chips.appendChild(el);
  });
  const ms = (lastData && lastData.machines) || [];
  const body = $('tbl-m');
  if (!ms.length){ body.innerHTML = '<tr><td colspan="7" class="empty">尚无 M 快照</td></tr>'; }
  else {
    body.innerHTML = '';
    ms.forEach(mm => {
      const tr = document.createElement('tr');
      tr.innerHTML = '<td>M' + mm.id + '</td><td>' + mm.state + '</td><td>P' + mm.processor + '</td>' +
        '<td class="' + (mm.detached ? 'amber' : '') + '">' + (mm.detached ? '是' : '否') + '</td>' +
        '<td>' + (mm.replacement ? '是' : '否') + '</td><td class="num">' + mm.long_syscalls + '</td>' +
        '<td class="num">' + mm.affinity_hits + '</td>';
      body.appendChild(tr);
    });
  }
}

function renderFiber(f){
  f = f || {};
  const last = f.last || {};
  $('fiber-done').textContent = int(f.completed||0);
  $('fiber-wall').textContent = last.wall_ms !== undefined ? fmt(last.wall_ms,1) + ' ms' : '-';
  $('fiber-speedup').textContent = last.speedup !== undefined ? fmt(last.speedup,1) + '×' : '-';
  $('fiber-serial').textContent = last.serial_estimate_ms !== undefined ? fmt(last.serial_estimate_ms,0) + ' ms' : '-';
  $('fiber-spawn').textContent = last.spawn_ms !== undefined ? fmt(last.spawn_ms,1) + ' ms' : '-';
  drawLines($('cv-fiber'), [
    {data:f.rate||[], color:'#a78bfa'},
    {data:(last.rate||[]), color:'#4cc2ff'}
  ], {labels:[{name:'完成/s',color:'#a78bfa'}]});
  $('fiber-note').textContent = (f.running ? '运行中 · ' : '') + (last.note || '尚未运行');
  const hist = f.history || [];
  const tb = $('tbl-fiber');
  if (!hist.length){ tb.innerHTML = '<tr><td colspan="6" class="empty">尚无实验</td></tr>'; return; }
  tb.innerHTML = '';
  hist.slice(0,12).forEach(h => {
    const tr = document.createElement('tr');
    tr.innerHTML = '<td>' + (h.at||'') + '</td><td class="num">' + int(h.n) + '</td><td>' + h.mode + '</td>' +
      '<td class="num">' + fmt(h.serial_estimate_ms,0) + ' ms</td>' +
      '<td class="num">' + fmt(h.wall_ms,1) + ' ms</td>' +
      '<td class="num green">' + fmt(h.speedup,1) + '×</td>';
    tb.appendChild(tr);
  });
}

function renderPrimitives(p){
  p = p || {};
  const items = p.items || [];
  const byKey = {};
  items.forEach(it => byKey[it.key] = it);
  const setText = (id, value) => { const el = $(id); if (el) el.textContent = value; };
  const fill = (key, prefix, noteId) => {
    const it = byKey[key];
    if (!it) return;
    setText(prefix+'-ops', int(it.ops));
    setText(prefix+'-rate', fmt(it.ops_per_sec,1));
    setText(prefix+'-avg', fmt(it.avg_wait_ms,3) + ' ms');
    setText(prefix+'-max', fmt(it.max_wait_ms,3) + ' ms');
    setText(prefix+'-to', int(it.timeouts));
    if (noteId) setText(noteId, (it.running ? '运行中 · ' : '') + (it.note||'空闲'));
  };
  fill('mutex','mutex','mutex-note');
  fill('condvar','condvar','condvar-note');
  fill('channel','channel','chan-note');
  fill('future','future',null);
  const tbody = $('tbl-prim');
  tbody.innerHTML = '';
  items.forEach(it => {
    const tr = document.createElement('tr');
    tr.innerHTML = '<td>' + it.label + '</td><td class="num">' + int(it.ops) + '</td>' +
      '<td class="num">' + fmt(it.ops_per_sec,1) + '</td><td class="num">' + fmt(it.avg_wait_ms,3) + '</td>' +
      '<td class="num ' + (it.timeouts>0?'amber':'') + '">' + it.timeouts + '</td>' +
      '<td class="' + (it.running?'green':'') + '">' + (it.running?'运行':'空闲') + '</td>';
    tbody.appendChild(tr);
  });
  const preset = p.preset || {};
  $('preset-note').textContent = '一键压测：' + (preset.running ? '运行中 ' + preset.done + '/' + preset.total : (preset.done||0) + '/' + (preset.total||5) + ' 完成');
  const mutex = byKey['mutex'] || {rate:[]};
  const cond = byKey['condvar'] || {rate:[]};
  const chan = byKey['channel'] || {rate:[]};
  drawLines($('cv-mutex'), [{data:mutex.rate||[], color:'#4cc2ff'}], {labels:[{name:'mutex ops/s',color:'#4cc2ff'}]});
  drawLines($('cv-condvar'), [{data:cond.rate||[], color:'#3ddc97'}], {labels:[{name:'condvar ops/s',color:'#3ddc97'}]});
  drawLines($('cv-chan'), [
    {data:chan.rate||[], color:'#4cc2ff'},
    {data:(byKey['future']||{}).rate||[], color:'#a78bfa'}
  ], {labels:[{name:'channel',color:'#4cc2ff'},{name:'future',color:'#a78bfa'}]});
}

function renderCompare(c, b){
  c = c || {}; b = b || {};
  const last = c.last;
  if (last){
    $('cmp-sync-p50').textContent = fmt(last.sync_mutex.p50_us,1) + ' us';
    $('cmp-std-p50').textContent = fmt(last.std_mutex.p50_us,1) + ' us';
    $('cmp-leak').textContent = last.std_mutex.thread_leaked ? '是（M 被卡死）' : '否';
    $('cmp-leak').className = 'v small ' + (last.std_mutex.thread_leaked ? 'red' : 'green');
    $('verdict').textContent = last.verdict || $('verdict').textContent;
  } else {
    $('cmp-sync-p50').textContent = '-';
    $('cmp-std-p50').textContent = '-';
    $('cmp-leak').textContent = '-';
  }
  const cur = b.current || {};
  const hasBench = (cur.n || 0) > 0;
  const g = cur.gmp || {}, bt = cur.bento || {};
  const gl = g.latency || {}, bl = bt.latency || {};
  $('bench-gmp').textContent = hasBench && gl.p50_ms !== undefined ? fmt(gl.p50_ms,2) + ' ms' : '-';
  $('bench-bento').textContent = hasBench && bl.p50_ms !== undefined ? fmt(bl.p50_ms,2) + ' ms' : '-';
  $('bench-tp').textContent = hasBench && g.throughput !== undefined ? fmt(g.throughput,0) + ' req/s' : '-';
  drawLines($('cv-bench'), [
    {data:(b.curves||{}).gmp_p50||[], color:'#4cc2ff'},
    {data:(b.curves||{}).bento_p50||[], color:'#a78bfa'}
  ], {labels:[{name:'GMP P50',color:'#4cc2ff'},{name:'bento P50',color:'#a78bfa'}]});
  $('cmp-note').textContent = cur.running ? '压测运行中…' :
    (cur.n ? ('最近：' + cur.kind + ' conc=' + cur.conc + ' n=' + cur.n +
      ' · GMP ' + fmt(gl.p50_ms,2) + 'ms vs bento ' + fmt(bl.p50_ms,2) + 'ms' +
      ' · bento 端口 ' + (b.bento_port||'-')) : '尚未运行');
  const hist = b.history || [];
  const tb = $('tbl-bench');
  if (!hist.length){ tb.innerHTML = '<tr><td colspan="6" class="empty">尚无对照</td></tr>'; return; }
  tb.innerHTML = '';
  hist.slice(0,10).forEach(h => {
    const gl2 = (h.gmp||{}).latency||{}, bl2 = (h.bento||{}).latency||{};
    const ratio = (gl2.p50_ms>0 && bl2.p50_ms>0) ? (bl2.p50_ms/gl2.p50_ms) : null;
    const tr = document.createElement('tr');
    tr.innerHTML = '<td>' + (h.at||'') + '</td><td class="num">' + h.conc + '</td><td class="num">' + h.n + '</td>' +
      '<td class="num blue">' + fmt(gl2.p50_ms,2) + '</td>' +
      '<td class="num violet">' + fmt(bl2.p50_ms,2) + '</td>' +
      '<td class="num ' + (ratio && ratio<1 ? 'red' : 'green') + '">' + (ratio?fmt(ratio,2)+'×':'-') + '</td>';
    tb.appendChild(tr);
  });
}

function renderMain(s, f){
  const curves = (s&&s.curves)||{};
  drawLines($('cv-main'), [
    {data:curves.runnable||[], color:'#4cc2ff', width:2},
    {data:curves.fibers_alive||[], color:'#a78bfa', width:2},
    {data:curves.park_rate||[], color:'#3ddc97', width:1.5},
    {data:(f&&f.rate)||[], color:'#ffc857', width:1.5},
    {data:curves.thread_count||[], color:'#7d8da6', width:1}
  ], {labels:[
    {name:'runnable',color:'#4cc2ff'},{name:'fibers',color:'#a78bfa'},
    {name:'park/s',color:'#3ddc97'},{name:'fiber done/s',color:'#ffc857'},
    {name:'threads',color:'#7d8da6'}]});
}

function renderBaseline(b){
  b = b || {};
  const s = b.scheduler || {}, e = b.events || {}, t = e.totals || {};
  const ok = !!b.ok;
  $('baseline-status').textContent = '30201 · ' + (ok ? '实时' : (b.stale ? '离线 · 保留上次成功数据' : '离线 · 尚无历史数据')) +
    ' · 请求耗时 ' + int(b.latency_ms) + 'ms · 数据年龄 ' + int(b.age_ms) + 'ms · 本地 pid ' + int(b.local_pid);
  const box = $('baseline-error');
  const err = b.error;
  if (err && !ok){
    box.hidden = false;
    box.innerHTML = '<b>错误码：</b>' + err.code + '\n<b>端点：</b>' + err.endpoint +
      '\n<b>原文：</b>' + err.message + '\n<b>排查：</b>' + err.hint;
  } else { box.hidden = true; box.textContent = ''; }
  $('bl-pid').textContent = b.external_pid ? int(b.external_pid) + (b.same_process ? '（同进程）' : '（外部进程）') : '-';
  $('bl-pm').textContent = (s.processor_count ?? '-') + ' P / ' + (s.worker_count ?? '-') + ' M';
  $('bl-runnable').textContent = int(s.runnable_total);
  $('bl-seq').textContent = int(e.seq_last) + '（published ' + int(e.published) + '）';
  $('bl-park').textContent = int(t.park_total) + ' / ' + int(t.wake_total);
  $('bl-g').textContent = int(t.g_created_total) + ' / ' + int(t.g_completed_total);
}

function renderScenarios(a){
  a = a || {};
  const rows = a.rows || [];
  const st = $('scen-status');
  if (a.running){
    st.textContent = '运行中：' + (a.stage_label || '') + ' · 已用 ' + int(a.elapsed_ms) + 'ms';
  } else if (a.error){
    st.innerHTML = '<b style="color:var(--red)">失败：</b>' + a.error;
  } else if (rows.length){
    st.textContent = (a.stage_label || '完成') + ' · 开始 ' + (a.started_at || '-') +
      ' · 结束 ' + (a.finished_at || '-') + ' · ' + int(a.elapsed_ms) + 'ms · ' + (a.note || '');
  } else {
    st.textContent = '未运行；点顶部「一键全场景对照」';
  }
  const tb = $('tbl-scen');
  if (!rows.length){
    tb.innerHTML = '<tr><td colspan="7" class="empty">' + (a.running ? '运行中，等待结果…' : '未运行') + '</td></tr>';
    return;
  }
  const shown = (v, unit) => (unit === 'bool') ? (v ? '是' : '否') : fmt(v, unit === '%' ? 2 : (unit === 'us' ? 1 : 1));
  tb.innerHTML = '';
  rows.forEach(r => {
    const tr = document.createElement('tr');
    tr.innerHTML = '<td>' + (r.group === 'lock' ? '锁对照' : '运行时对照') + '</td>' +
      '<td>' + r.metric + '</td>' +
      '<td class="num left">' + shown(r.left, r.unit) + '</td>' +
      '<td class="num right">' + shown(r.right, r.unit) + '</td>' +
      '<td>' + r.unit + '</td>' +
      '<td class="win">' + (r.winner === 'left' ? '左' : r.winner === 'right' ? '右' : r.winner === 'tie' ? '平' : '-') + '</td>' +
      '<td style="white-space:normal;color:var(--muted)">' + (r.note || '') + '</td>';
    tb.appendChild(tr);
  });
}

function togglePause(){
  paused = !paused;
  const btn = $('pause-btn');
  btn.textContent = paused ? '继续' : '暂停';
  btn.className = paused ? 'warn' : '';
  $('verdict').innerHTML = paused ? '曲线已暂停（数字仍每 500ms 更新）' : '曲线已恢复';
}

async function clearCurves(){
  try{
    await api('./api/reset', {method:'POST'});
    ['cv-sched','cv-fiber','cv-mutex','cv-condvar','cv-chan','cv-bench','cv-main'].forEach(id => {
      const c = $(id); if (c) c.getContext('2d').clearRect(0,0,c.width,c.height);
    });
    $('verdict').innerHTML = '曲线与历史已清空（调度器与服务本身未重置）';
  }catch(e){
    $('verdict').innerHTML = '<b>清空失败：</b>' + e.message;
  }
}

function renderEvents(events){
  if (!events || !events.length) return;
  lastEvents = events;
  const box = $('event-chips');
  box.innerHTML = '';
  events.slice(-10).forEach(e => {
    const el = document.createElement('span');
    el.className = 'chip ' + (e.type==='park'?'warn':(e.type==='completed'?'ok':(e.type==='failed'?'bad':'')));
    el.textContent = e.type + ' G' + e.g + ' M' + e.m + ' P' + e.p;
    box.appendChild(el);
  });
}

async function tick(){
  try{
    const s = await api('./api/snapshot');
    lastData = s;
    setConn(true, '实时');
    $('clock').textContent = new Date().toLocaleTimeString('zh-CN', {hour12:false});
    $('cpu-count').textContent = (s.runtime||{}).cpus ?? '-';
    $('thread-count').textContent = (s.runtime||{}).threads ?? '-';
    $('rss').textContent = ((s.runtime||{}).rss_kb ? Math.round(s.runtime.rss_kb/1024) + ' MB' : '-');
    $('port').textContent = s.http_port ?? '-';
    $('uptime').textContent = s.uptime_ms ? Math.round(s.uptime_ms/1000) + 's' : '-';
    renderScheduler(s.scheduler);
    renderFiber(s.fiber);
    renderPrimitives(s.primitives);
    renderCompare(s.lockcompare, s.bench);
    renderBaseline(s.baseline);
    renderScenarios(s.allscenarios);
    renderMain(s.scheduler, s.fiber);
    renderEvents(s.recent_events);
  }catch(e){
    setConn(false, '离线');
    const el = $('verdict');
    if (el) el.innerHTML = '<b>快照请求失败：</b>' + ((e && e.message) || e);
  }
}

tick();
timer = setInterval(tick, 500);
</script>
</body>
</html>
)HTML";

}  // namespace demo01
