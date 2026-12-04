'use strict';

/* Go2Cpp 抖音演示前端：无框架、hash 路由、移动端优先。
   本轮接入真实登录（Bearer token 存 sessionStorage，每标签隔离）、上传发布、评论、收藏、
   通知已读、资料编辑；读接口（feed/详情/搜索）保持匿名可访问。
   U16：直播页 ?hls=1 支持 hls_url 指定 MediaMTX 的 HLS 地址（缺省仍用本地切片）。
   U25：主播可在直播间用浏览器摄像头经 WHIP 推流到 MediaMTX，观众侧优先播
   MediaMTX 落盘的 HLS 切片（douyin 静态目录），失败回退本地切片/MP4。 */

const $ = (selector, root = document) => root.querySelector(selector);
const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));
const PAGE_SIZE = 8;

// BUG-9：后退时由 SPA 自己恢复 Feed 滚动位置，禁用浏览器的自动恢复。
if ('scrollRestoration' in history) history.scrollRestoration = 'manual';

const AUTH = {
  // H41 多标签隔离：token 只读本标签 sessionStorage；不再回退 localStorage，
  // 否则新标签会自动继承别的标签的登录态（跨标签污染）。
  token: sessionStorage.getItem('douyin_token') || '',
  user: null,
};

/* H10：本地状态按账号隔离。uid 取自 AUTH.user.id；未登录统一用 guest。
   只用 uid 做 key 后缀，不清空其他账号的数据（各账号各存各的）。 */
function currentUid() {
  const id = AUTH.user ? Number(AUTH.user.id) : 0;
  return Number.isFinite(id) && id > 0 ? id : 0;
}

/* ---------------- 功能扩展（2026-11-30）：主题 / 倍速 / 进度 ---------------- */

const SPEED_OPTIONS = [0.5, 1, 1.25, 1.5, 2];

function currentTheme() {
  return localStorage.getItem('douyin_theme') === 'light' ? 'light' : 'dark';
}

function applyTheme(theme) {
  const next = theme === 'light' ? 'light' : 'dark';
  document.documentElement.dataset.theme = next;
  localStorage.setItem('douyin_theme', next);
  const meta = document.querySelector('meta[name="theme-color"]');
  if (meta) meta.setAttribute('content', next === 'light' ? '#f6f7fb' : '#0b0b10');
}

applyTheme(currentTheme());

function savedSpeed() {
  const value = Number(localStorage.getItem('douyin_speed') || '1');
  return SPEED_OPTIONS.includes(value) ? value : 1;
}

function saveSpeed(value) {
  const speed = SPEED_OPTIONS.includes(Number(value)) ? Number(value) : 1;
  localStorage.setItem('douyin_speed', String(speed));
  return speed;
}

function progressKey(id) {
  // H10：播放进度按账号隔离，避免 user02 接着 user01 的进度播。
  const uid = currentUid();
  return uid ? `douyin_progress_u${uid}_${id}` : `douyin_progress_guest_${id}`;
}

function loadLocalProgress(id) {
  try {
    const value = JSON.parse(localStorage.getItem(progressKey(id)) || 'null');
    if (!value || !(Number(value.progress_ms) > 0)) return null;
    return { progress_ms: Number(value.progress_ms), duration_ms: Number(value.duration_ms) || 0 };
  } catch (error) {
    return null;
  }
}

function saveLocalProgress(id, progressMs, durationMs) {
  try {
    localStorage.setItem(progressKey(id), JSON.stringify({
      progress_ms: Math.max(0, Math.round(progressMs)),
      duration_ms: Math.max(0, Math.round(durationMs)),
      at: Date.now(),
    }));
  } catch (error) {
    /* 隐私模式/配额满时忽略，不影响播放 */
  }
}

const state = {
  route: null,
  renderToken: 0,
  users: null,
  tags: null,
  allVideos: null,
  feed: { items: [], cursor: 0, done: false, loading: false, count: 0, total: 0, tab: 'recommend', degraded: false },
  feedObserver: null,
  seen: loadSeen(),
  feedRestore: false,
  feedScroll: 0,
  searchType: 'video',
  searchSort: 'hot',
  notifications: [],
  userStats: null,
  publishFile: null,
  publishDurationMs: 0,
  publishTooLong: false,
  publishTags: [],
  publishKey: '',
  publishVideoId: 0,
  authMode: 'login',
  // P3-1：未登录被拦截后的原因，带到登录页显示（toast 会被导航清掉）。
  loginNotice: '',
  replyTo: 0,
  replyUser: '',
  replyVideoId: 0,
  profileTab: 'works',
  collectionFormOpen: false,
  editingProfile: false,
  msgTab: 'notif',
  notifUnread: 0,
  msgTimer: 0,
  msgRefreshing: false,
  conversations: null,
  conversationUnread: 0,
  dmPeer: 0,
  dmPeerUser: null,
  dmMessages: [],
  dmDraft: '',
  dmTimer: 0,
  // F5：详情页分享需要作者 id / 标题，视频页加载时缓存，避免分享弹窗再查一次。
  lastVideo: null,
  // F6：青少年模式状态缓存（仅状态 + 视觉提示，不做真实时长限制）。
  teenMode: null,
  blockedIds: [],
  isAdmin: false,
  adminTab: 'queue',
  adminQueue: [],
  adminReports: [],
  reviewReasons: [],
  // L4：在线列表（60s 活跃近似）——前 5 展示 + 弹层前 20，known 用于进场提示去重。
  liveViewers: [],
  liveViewerCount: 0,
  liveKnownViewers: new Set(),
  liveViewersInit: false,
  // P3-1：已渲染弹幕的 message id 集合，本地发送与轮询共用，防止同一条渲染两次。
  liveSeenIds: new Set(),
  // H36 指标 5：弹幕节点上限。直播间长时间挂机只保留最近 120 条消息节点，
  // 超出从头部移除（DOM 数量恒定，避免长列表拖慢渲染/内存）；滚动位置由
  // appendLiveChat / trimLiveChat 负责保持。
  liveChatMax: 120,
  // P3-2：header「弹幕 N」的当前值，发送/轮询时同步更新，不用等页面刷新。
  liveMessageCount: 0,
  // P3-1：发送中互斥标记——Enter 连按 / Enter+点「发送」不会重复提交同一条弹幕。
  liveSending: false,
  // H45 视频弹幕：items 是已拉到的全部条目（含已发射/未到点），
  // launched 记录已上屏的 id（seek 后不重复补发），lastId 用于 after_id 增量，
  // lanes 记录每条轨道最近一次发射时间（同秒多条纵向错开）。
  danmaku: {
    videoId: 0,
    items: [],
    seen: new Set(),
    launched: new Set(),
    lastId: 0,
    timer: 0,
    enabled: true,
    sending: false,
    lanes: [],
    lastTickMs: 0,
  },
  // U13：HLS 演示（本地 ffmpeg 切片）——请求标记 / hls.js 实例 / 按需加载缓存。
  // U16：liveHlsUrl 非空时改播真实推流（MediaMTX 的 master playlist），空则回退本地切片。
  liveHlsRequested: false,
  liveHlsVisibilityHandler: null,
  // H2：true 表示用户显式带 ?hls=1（技术提示保留「暂无画面」）；观众端
  // autoHls 自动探测时用「主播还未开启画面」，不把技术失败直接甩给观众。
  liveHlsExplicit: false,
  liveHlsUrl: '',
  liveHlsPlayer: null,
  liveHlsLoader: null,
  // G0b：观众 HLS 失败后的 2s 重试计时器（离开/结束时要清掉，避免空转）。
  liveHlsRetryTimer: 0,
  // H33：观众端 WHEP（WebRTC）低延迟会话。默认优先 WHEP，失败自动回退 HLS；
  // liveWhepPc/Stream 是接收侧 PeerConnection 与远端 MediaStream，
  // liveWhepTimer 是 8s 连接超时，liveWhepAbort 中断仍在飞的信令请求，
  // liveWhepVisibilityHandler 只做「恢复可见后继续播放」，不 stopLoad。
  liveWhepRequested: false,
  liveWhepUrl: '',
  liveWhepPc: null,
  liveWhepStream: null,
  liveWhepStartedAt: 0,
  liveWhepTimer: 0,
  liveWhepAbort: null,
  liveWhepVisibilityHandler: null,
  // U25：WHIP 推流会话（RTCPeerConnection + 本地 MediaStream），离房/结束统一停止。
  liveCamera: null,
  // H2：WHIP 连接状态机 idle → connecting → live / failed；liveWhipTimer 是
  // 10s 连接超时，liveWhipCancel 用于离房/结束直播时打断仍在等待的握手中。
  livePublishState: 'idle',
  liveWhipTimer: 0,
  liveWhipCancel: null,
  // H42：断流恢复的第几次尝试（0 = 未恢复中），render 时 badge 显示进度。
  liveWhipRecoverAttempt: 0,
  // 开播/进房都不持有待用流：摄像头只在主播手动点「摄像头开播」时才采集。
  livePublishing: false,
  liveIsHost: false,
  // H11：当前直播间的主播 id。推流必须绑定自己的房间（见 beginPublish 校验）。
  liveHostId: 0,
  // H1（幽灵直播间）：主播心跳计时器（10s）；后端 100 分钟无心跳才判 ended。
  liveHeartbeatTimer: 0,
  editVideoId: 0,
  // 应用内 hash 跳转计数：详情页「返回」据此判断能否 history.back()。
  internalNav: 0,
};

class ApiError extends Error {
  constructor(status, message, payload) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.payload = payload;
  }
}

/* ---------------- 登录态 ---------------- */

function meId() {
  // BUG-8：未登录没有「我的 id」，不能回退到 1（否则会展示 user01 的主页）。
  return AUTH.user ? Number(AUTH.user.id) : 0;
}

function setAuth(token, user) {
  AUTH.token = token || '';
  AUTH.user = user || null;
  // F6：切换账号后青少年模式缓存必须失效，避免把上一个账号的开关带到新会话。
  state.teenMode = null;
  // H10：已看列表跟着账号走——只切到当前账号的 key，不清空其他账号的列表。
  state.seen = loadSeen();
  // H10：切换账号后推荐流缓存作废，避免把上一账号的 feed（及其已看标记）带过来。
  state.feed = {
    items: [], cursor: 0, done: false, loading: false, count: 0, total: 0,
    tab: 'recommend', degraded: false,
  };
  state.feedRestore = false;
  // H41 多标签隔离：登录态只写本标签 sessionStorage；绝不写 localStorage
  // （localStorage 跨标签共享，会让别的标签继承/丢失登录态）。
  if (token) {
    sessionStorage.setItem('douyin_token', token);
  } else {
    sessionStorage.removeItem('douyin_token');
  }
  // 迁移清理：旧版本把 token 写进 localStorage，这里删掉，避免旧值被任何标签读到。
  localStorage.removeItem('douyin_token');
  updateAuthEntry();
}

function clearAuth() {
  setAuth('', null);
}

function updateAuthEntry() {
  const entry = $('#authEntry');
  if (!entry) return;
  if (AUTH.user) {
    entry.textContent = '@' + (AUTH.user.nickname || AUTH.user.username);
    entry.href = `#/profile/${AUTH.user.id}`;
    entry.dataset.state = 'ok';
  } else {
    entry.textContent = '登录';
    entry.href = '#/login';
    entry.dataset.state = '';
  }
  const profileTab = document.querySelector('.tab[data-tab="profile"]');
  if (profileTab) {
    // BUG-8：未登录点「我」应去登录页，而不是 user01 的主页。
    profileTab.href = AUTH.user ? `#/profile/${meId()}` : '#/login';
  }
}

async function restoreAuth() {
  // BUG-8：无 token 也要刷新「我」的入口，避免静态 HTML 的 #/profile/1 生效。
  if (!AUTH.token) { updateAuthEntry(); return; }
  try {
    AUTH.user = await api('/api/auth/me', { allow401: true });
  } catch {
    clearAuth();
  }
  updateAuthEntry();
  // H10：/api/auth/me 拿到 uid 后才确定账号；已看列表切到该账号的 key。
  state.seen = loadSeen();
}

/* ---------------- 基础工具 ---------------- */

function esc(value) {
  return String(value == null ? '' : value).replace(/[&<>"']/g, (ch) => ({
    '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;',
  }[ch]));
}

function asset(path) {
  if (!path) return '';
  if (/^https?:\/\//i.test(path)) return path;
  return '/' + String(path).replace(/^\/+/, '');
}

function fmtCount(value) {
  const n = Number(value) || 0;
  if (n >= 10000) return (n / 10000).toFixed(1).replace(/\.0$/, '') + 'w';
  return String(n);
}

function fmtDuration(ms) {
  const total = Math.max(0, Math.round((Number(ms) || 0) / 1000));
  const minutes = Math.floor(total / 60);
  const seconds = total % 60;
  return `${minutes}:${String(seconds).padStart(2, '0')}`;
}

function timeAgo(seconds) {
  const ts = Number(seconds) || 0;
  if (!ts) return '';
  const diff = Math.max(0, Math.floor(Date.now() / 1000) - ts);
  if (diff < 60) return '刚刚';
  if (diff < 3600) return `${Math.floor(diff / 60)} 分钟前`;
  if (diff < 86400) return `${Math.floor(diff / 3600)} 小时前`;
  if (diff < 86400 * 7) return `${Math.floor(diff / 86400)} 天前`;
  return new Date(ts * 1000).toLocaleDateString('zh-CN');
}

function avatar(name, url, extra = '') {
  const initial = esc(String(name || '?').trim().charAt(0) || '?');
  return `<span class="avatar ${extra}"><span class="avatar-fallback">${initial}</span>${
    url ? `<img src="${esc(url)}" alt="" loading="lazy" onerror="this.remove()">` : ''
  }</span>`;
}

let toastTimer = 0;
let toastSeq = 0;
function toast(message, kind = 'info') {
  const el = $('#toast');
  if (!el) return;
  const seq = ++toastSeq;
  el.textContent = message;
  el.dataset.kind = kind;
  el.classList.add('show');
  clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => {
    el.classList.remove('show');
    // P3-1：淡出（0.2s）结束后清空文本。只去掉 .show 时 opacity=0 的节点仍占
    // 129×39、role=status 的文本常驻，读屏与自动化探针仍判定「可见」；
    // 这里让提示真正消失，而不是视觉淡出、DOM 里一直挂着。
    window.setTimeout(() => {
      if (seq === toastSeq) el.textContent = '';
    }, 240);
  }, 2800);
}

/// P3-1：toast 节点在 #view 之外，SPA 换页不会动它；导航时主动清掉 show 与定时器，
/// 否则只能等 2.8s 定时器（后台标签页还会被节流），表现为跨页面残留。
function clearToast() {
  toastSeq += 1;  // 作废旧定时器的清空回调，避免清掉下一条 toast
  clearTimeout(toastTimer);
  toastTimer = 0;
  const el = $('#toast');
  if (!el) return;
  el.classList.remove('show');
  el.textContent = '';
}

async function api(path, options = {}) {
  const { allow401 = false, ...init } = options;
  const controller = new AbortController();
  const timer = window.setTimeout(() => controller.abort(), 20000);
  const headers = { Accept: 'application/json', ...(init.headers || {}) };
  if (AUTH.token) headers.Authorization = `Bearer ${AUTH.token}`;
  try {
    const response = await fetch(path, {
      cache: 'no-store',
      ...init,
      headers,
      signal: controller.signal,
    });
    const text = await response.text();
    let payload = null;
    try { payload = text ? JSON.parse(text) : null; } catch { payload = null; }
    if (!response.ok) {
      if (response.status === 401 && AUTH.token && !allow401) {
        clearAuth();
      }
      const detail = payload && (payload.detail || payload.error);
      throw new ApiError(response.status, detail || `HTTP ${response.status}`, payload);
    }
    return payload;
  } catch (error) {
    if (error.name === 'AbortError') throw new ApiError(0, '请求超时（20s）');
    if (error instanceof ApiError) throw error;
    throw new ApiError(0, '网络连接不可用，请检查网络后重试');
  } finally {
    clearTimeout(timer);
  }
}

async function ensureUsers() {
  if (!state.users) {
    const data = await api('/api/users?limit=30');
    state.users = new Map((data.items || []).map((user) => [user.id, user]));
  }
  return state.users;
}

async function ensureTags() {
  if (!state.tags) {
    const data = await api('/api/tags?limit=50');
    state.tags = data.items || [];
  }
  return state.tags;
}

async function ensureAllVideos() {
  if (!state.allVideos) {
    const data = await api('/api/videos?limit=60');
    state.allVideos = data.items || [];
  }
  return state.allVideos;
}

function userOf(video) {
  return state.users ? state.users.get(video.author_id) : null;
}

/* ---------------- F6：青少年模式（仅状态 + 视觉提示） ---------------- */

/// 读取当前账号的青少年模式设置并缓存；未登录/旧 token 一律按关闭处理。
async function ensureTeenMode() {
  if (!AUTH.token) {
    state.teenMode = { enabled: false };
    return state.teenMode;
  }
  if (state.teenMode) return state.teenMode;
  try {
    state.teenMode = await api('/api/users/me/teen-mode', { allow401: true });
  } catch (error) {
    state.teenMode = { enabled: false };
  }
  return state.teenMode;
}

/// 只做视觉提示：如实说明本演示不按每日时长拦截播放。
function teenBannerHtml() {
  if (!state.teenMode || !state.teenMode.enabled) return '';
  return `<div class="teen-banner" role="note">青少年模式 · 已开启
    <span>本演示仅展示状态与提示，不限制实际观看时长</span></div>`;
}

/* ---------------- 三态视图 ---------------- */

function skeletonFeed() {
  return `<div class="page-head"><div>
      <div class="skeleton" style="width:120px;height:22px"></div>
      <div class="skeleton" style="width:190px;height:10px;margin-top:9px"></div>
    </div></div>
    <div class="sk-feed">
      ${[0, 1, 2].map(() => `<div class="sk-card"><div class="sk-cover skeleton"></div>
        <div class="sk-line w60 skeleton"></div><div class="sk-line w35 skeleton"></div></div>`).join('')}
    </div>`;
}

function loadingView(route) {
  if (route.name === 'feed') return skeletonFeed();
  if (route.name === 'video') {
    return `<div class="detail"><div class="skeleton" style="aspect-ratio:16/9;border-radius:18px"></div>
      <div class="sk-feed" style="padding:0">
        <div class="sk-line w60 skeleton" style="margin:0"></div>
        <div class="sk-line w35 skeleton" style="margin:0"></div>
        <div class="sk-line skeleton" style="margin:0"></div>
        <div class="sk-line skeleton" style="margin:0"></div>
      </div></div>`;
  }
  if (route.name === 'profile') {
    return `<div class="profile-head"><div class="skeleton" style="width:88px;height:88px;border-radius:50%"></div>
      <div style="flex:1;display:grid;gap:8px"><div class="skeleton" style="height:20px;width:50%"></div>
      <div class="skeleton" style="height:12px;width:70%"></div>
      <div class="skeleton" style="height:12px;width:40%"></div></div></div>
      <div class="sk-feed"><div class="skeleton" style="height:220px;border-radius:12px"></div></div>`;
  }
  if (route.name === 'search') {
    return `<div class="search-bar"><div class="skeleton" style="flex:1;height:44px;border-radius:999px"></div></div>
      <div class="tag-cloud">${[0, 1, 2, 3, 4].map(() => `<div class="skeleton" style="width:72px;height:30px;border-radius:999px"></div>`).join('')}</div>
      <div class="sk-feed">${[0, 1, 2].map(() => `<div class="sk-row"><div class="sk-avatar skeleton"></div><div class="sk-block skeleton"></div></div>`).join('')}</div>`;
  }
  if (route.name === 'messages') {
    return `<div class="page-head"><div><div class="skeleton" style="width:90px;height:22px"></div></div></div>
      <div class="sk-feed">${[0, 1, 2, 3].map(() => `<div class="sk-row"><div class="sk-avatar skeleton"></div><div class="sk-block skeleton"></div></div>`).join('')}</div>`;
  }
  return `<div class="sk-feed"><div class="skeleton" style="height:120px;border-radius:18px"></div>
    <div class="skeleton" style="height:120px;border-radius:18px"></div>
    <div class="skeleton" style="height:120px;border-radius:18px"></div></div>`;
}

function emptyView(icon, title, text, cta = '') {
  return `<section class="state"><span class="state-icon">${icon}</span>
    <h2>${esc(title)}</h2><p>${text}</p>${cta}</section>`;
}

function loginPrompt(title = '需要登录') {
  return emptyView('登', title, '登录后可上传、评论、收藏和管理通知。',
    '<a class="primary-btn" href="#/login">去登录 / 注册</a>');
}

function errorView(error) {
  // BUG-8：面向用户的错误页只给可行动提示，不暴露内网地址、启动命令或原始英文错误。
  const status = error instanceof ApiError ? Number(error.status) || 0 : 0;
  const offline = status === 0;
  const title = offline ? '网络连接不可用' : status === 404 ? '内容不存在' : '服务暂时不可用';
  const text = offline
    ? '请检查网络连接后重试。'
    : status === 404 ? '该内容可能已被删除或下架。' : '请稍后重试，或返回首页继续浏览。';
  return `<section class="state"><span class="state-icon">!</span>
    <h2>${esc(title)}</h2><p>${esc(text)}</p>
    <button class="primary-btn" type="button" data-action="retry">重试</button>
    <p class="hint">多次失败可稍后再试，已保存的内容不会丢失。</p></section>`;
}

function pageHead(title, subtitle, right = '') {
  return `<div class="page-head"><div><h1>${esc(title)}</h1><p>${esc(subtitle)}</p></div>${
    right ? `<span class="count">${esc(right)}</span>` : ''
  }</div>`;
}

/* ---------------- Feed ---------------- */

const SEEN_TTL_MS = 24 * 3600 * 1000;

/* H10：已看列表 key = douyin_seen_v1_u<uid>；未登录 = douyin_seen_v1_guest。 */
function seenKey() {
  const uid = currentUid();
  return uid ? `douyin_seen_v1_u${uid}` : 'douyin_seen_v1_guest';
}

function loadSeen() {
  try {
    const raw = JSON.parse(localStorage.getItem(seenKey()) || '{}');
    const now = Date.now();
    const kept = {};
    Object.keys(raw).forEach((id) => {
      const ts = Number(raw[id]) || 0;
      if (now - ts < SEEN_TTL_MS) kept[id] = ts;
    });
    return kept;
  } catch {
    return {};
  }
}

function saveSeen() {
  const ids = Object.keys(state.seen);
  if (ids.length > 400) {
    ids.sort((a, b) => state.seen[a] - state.seen[b]);
    ids.slice(0, ids.length - 400).forEach((id) => { delete state.seen[id]; });
  }
  try {
    localStorage.setItem(seenKey(), JSON.stringify(state.seen));
  } catch {
    /* 隐私模式/配额不足时忽略，客户端仍在本页内去重 */
  }
}

function markSeen(videos) {
  const now = Date.now();
  (videos || []).forEach((video) => {
    if (video && video.id) state.seen[video.id] = now;
  });
  saveSeen();
}

function seenParam() {
  return Object.keys(state.seen).slice(-200).join(',');
}

function clearSeen() {
  state.seen = {};
  try {
    localStorage.removeItem(seenKey());
  } catch {
    /* ignore */
  }
}

function feedTabsHtml(active) {
  return `<div class="seg" id="feedSeg">
    <button class="${active === 'recommend' ? 'active' : ''}" type="button" data-action="feed-tab" data-tab="recommend">推荐</button>
    <button class="${active === 'following' ? 'active' : ''}" type="button" data-action="feed-tab" data-tab="following">关注</button>
  </div>`;
}

function feedCard(video) {
  const user = userOf(video);
  // P3-2：作者就是当前登录用户时不渲染关注按钮（author_id 统一 Number 比较）。
  const isMine = Boolean(AUTH.user) && Number(video.author_id) === Number(AUTH.user.id);
  const cover = asset(video.cover);
  const authorAvatar = user ? avatar(user.nickname, asset(user.avatar)) : avatar(video.author, '');
  const tags = (video.tags || []).slice(0, 4)
    .map((tag) => `<a class="tag" href="#/topic/${encodeURIComponent(tag)}">#${esc(tag)}</a>`)
    .join('');
  return `<article class="video-card">
    <a class="cover" href="#/video/${video.id}" aria-label="播放 ${esc(video.title)}">
      <img src="${esc(cover)}" alt="${esc(video.title)}封面" loading="lazy" onerror="this.style.opacity=0">
      ${video.kind === 'long' ? '<span class="kind-badge cover-kind">长视频</span>' : ''}
      <span class="play-badge">▶</span>
      <span class="duration">${fmtDuration(video.duration_ms)}</span>
    </a>
    <div class="card-body">
      <h3 class="card-title"><a href="#/video/${video.id}">${esc(video.title)}</a></h3>
      <div class="card-meta">
        <a class="author" href="#/profile/${video.author_id}">${authorAvatar}<span>${esc(video.author)}</span></a>
        <span class="likes">♥ <b>${fmtCount(video.like_count)}</b></span>
        ${AUTH.user && !isMine ? `<button class="ghost-btn card-follow" type="button" data-action="follow" data-id="${video.author_id}" data-following="${video.author_following ? 'true' : 'false'}">${video.author_following ? '已关注' : '关注'}</button>` : ''}
      </div>
      <div class="tags">${tags}</div>
    </div>
  </article>`;
}

async function feedPage() {
  const tab = state.feed.tab === 'following' ? 'following' : 'recommend';
  await ensureTeenMode();
  // BUG-9：从详情页后退时复用已加载列表与滚动位置，不重新生成推荐流。
  const cached = state.feedRestore && state.feed.tab === tab && state.feed.items.length > 0;
  if (cached) {
    const subtitle = tab === 'following'
      ? '关注作者的最新作品 · 时间倒序'
      : '为你推荐';
    return teenBannerHtml() +
      pageHead(tab === 'following' ? '关注' : '推荐', subtitle, `共 ${state.feed.total} 条`) +
      feedTabsHtml(tab) +
      `<div class="feed-grid" id="feedList">${state.feed.items.map(feedCard).join('')}</div>
       <div class="feed-more" id="feedSentinel">${state.feed.done ? `已经到底了 · 共 ${state.feed.count} 条` : '上滑加载更多'}</div>`;
  }
  state.feed = { items: [], cursor: 0, done: false, loading: false, count: 0, total: 0, tab, degraded: false };
  if (tab === 'following' && !AUTH.token) {
    return pageHead('关注', '只看你关注作者的作品', '需登录') + feedTabsHtml(tab) +
      loginPrompt('登录后查看关注');
  }
  let feed = null;
  try {
    feed = await api(`/api/feed?tab=${tab}&limit=${PAGE_SIZE}&exclude=${encodeURIComponent(seenParam())}`);
    await ensureUsers().catch(() => null);
  } catch (error) {
    if (tab === 'following' && error instanceof ApiError && error.status === 401) {
      clearAuth();
      return pageHead('关注', '只看你关注作者的作品', '需登录') + feedTabsHtml(tab) +
        loginPrompt('登录后查看关注');
    }
    return pageHead(tab === 'following' ? '关注' : '推荐', 'Feed 加载失败', '') +
      feedTabsHtml(tab) + errorView(error);
  }
  // 首页去重由服务端 exclude + cursor 保证；这里不再按 state.feed.items 过滤，
  // 否则注册等场景的并发 render（hashchange + 手动 render）会把整页误判成重复。
  const items = feed.items || [];
  markSeen(items);
  state.feed.items = items;
  state.feed.count = items.length;
  state.feed.total = Number(feed.total) || items.length;
  state.feed.cursor = Number(feed.next_cursor) || 0;
  state.feed.done = !feed.has_more;
  state.feed.degraded = Boolean(feed.degraded);
  const subtitle = tab === 'following'
    ? '关注作者的最新作品 · 时间倒序'
    : '为你推荐';
  const note = state.feed.degraded
    ? '<p class="hint" style="padding:0 16px 8px">推荐服务降级：已回退时间序</p>'
    : '';
  const body = items.length
    ? `<div class="feed-grid" id="feedList">${items.map(feedCard).join('')}</div>
       <div class="feed-more" id="feedSentinel">${state.feed.done ? `已经到底了 · 共 ${state.feed.count} 条` : '上滑加载更多'}</div>`
    : emptyView('影', tab === 'following' ? '关注的人还没发作品' : '今天的推荐刷完了',
        tab === 'following' ? '去推荐页逛逛，关注喜欢的作者。' : '24 小时内不重复推荐，可清空已看去重后重新刷。',
        tab === 'following'
          ? '<button class="primary-btn" type="button" data-action="feed-tab" data-tab="recommend">去看推荐</button>'
          : '<button class="primary-btn" type="button" data-action="reset-seen">换一批 / 清空已看</button>');
  return teenBannerHtml() +
    pageHead(tab === 'following' ? '关注' : '推荐', subtitle, `共 ${state.feed.total} 条`) +
    feedTabsHtml(tab) + note + body;
}

async function loadMoreFeed() {
  if (state.feed.loading || state.feed.done) return;
  state.feed.loading = true;
  const sentinel = $('#feedSentinel');
  if (sentinel) sentinel.textContent = '加载中…';
  try {
    const params = new URLSearchParams({
      tab: state.feed.tab,
      limit: String(PAGE_SIZE),
      cursor: String(state.feed.cursor),
    });
    if (state.feed.tab !== 'following') params.set('exclude', seenParam());
    const data = await api('/api/feed?' + params.toString());
    const items = (data.items || []).filter(
      (video) => !state.feed.items.some((x) => x.id === video.id));
    markSeen(items);
    if (!items.length) {
      state.feed.done = true;
    } else {
      const list = $('#feedList');
      if (list) list.insertAdjacentHTML('beforeend', items.map(feedCard).join(''));
      state.feed.items.push(...items);
      state.feed.count += items.length;
      state.feed.cursor = Number(data.next_cursor) || state.feed.cursor;
      state.feed.total = Number(data.total) || state.feed.total;
      if (!data.has_more) state.feed.done = true;
    }
    if (sentinel) {
      sentinel.textContent = state.feed.done
        ? `已经到底了 · 共 ${state.feed.count} 条`
        : '上滑加载更多';
    }
  } catch (error) {
    if (sentinel) {
      sentinel.innerHTML = '<button class="ghost-btn" type="button" data-action="more-feed">加载失败，点击重试</button>';
    }
  } finally {
    state.feed.loading = false;
  }
}

function setupFeedObserver() {
  state.feedObserver?.disconnect();
  const sentinel = $('#feedSentinel');
  if (!sentinel || state.feed.done) return;
  const next = () => {
    state.feedObserver?.disconnect();
    loadMoreFeed().then(() => setupFeedObserver());
  };
  if (!('IntersectionObserver' in window)) {
    sentinel.innerHTML = '<button class="ghost-btn" type="button" data-action="more-feed">加载更多</button>';
    return;
  }
  state.feedObserver = new IntersectionObserver((entries) => {
    if (entries.some((entry) => entry.isIntersecting)) next();
  }, { rootMargin: '480px 0px' });
  state.feedObserver.observe(sentinel);
}

/* ---------------- 视频详情 ---------------- */

/* H47：评论里的 @昵称 -> 用户主页链接；昵称来自 state.users（真实用户），
   匹配不到用户时保持纯文本（与后端「找不到昵称忽略」一致）。
   最长昵称优先，避免 @小食 抢先命中 @山野小食光。 */
function commentContentHtml(content) {
  const text = String(content || '');
  const users = state.users ? Array.from(state.users.values()) : [];
  const names = users
    .map((user) => ({ id: Number(user.id) || 0, name: String(user.nickname || '') }))
    .filter((user) => user.id > 0 && user.name)
    .sort((left, right) => right.name.length - left.name.length);
  let out = '';
  let index = 0;
  while (index < text.length) {
    if (text[index] === '@') {
      const hit = names.find((user) => text.startsWith(user.name, index + 1));
      if (hit) {
        out += `<a class="mention" href="#/user/${hit.id}" data-uid="${hit.id}">@${esc(hit.name)}</a>`;
        index += 1 + hit.name.length;
        continue;
      }
    }
    const next = text.indexOf('@', index + 1);
    const end = next < 0 ? text.length : next;
    out += esc(text.slice(index, end));
    index = end;
  }
  return out;
}

function commentHtml(comment, replies = [], orphan = false) {
  const reply = Number(comment.parent_id) > 0;
  // H47：非本人且未关注的评论作者显示「关注」小按钮。following 由后端
  // GET /api/videos/:id/comments 注入；旧后端没有该字段时保持不显示。
  const uid = Number(comment.user_id) || 0;
  const me = AUTH.user ? Number(AUTH.user.id) : 0;
  const canFollow = me > 0 && uid > 0 && uid !== me && comment.following === false;
  const followButton = canFollow
    ? `<button class="link-btn comment-follow" type="button" data-action="follow"
        data-id="${uid}" data-following="false" aria-label="关注 ${esc(comment.user)}">关注</button>`
    : '';
  const parentUser = reply ? String(comment.parent_user || '').trim() : '';
  // BUG-6：回复自己也要带 @昵称，不能因为 parentUser 等于当前用户就省略。
  const showAt = Boolean(parentUser);
  const target = reply
    ? `<span class="reply-target"${parentUser ? ` data-parent-user="${esc(parentUser)}"` : ''}>回复${showAt ? ` @${esc(parentUser)}：` : '：'}</span>`
    : '';
  // 嵌套回复：递归渲染 children（groupComments 已按 depth<=4 挂好）。
  const nested = (comment.children || replies || [])
    .map((child) => commentHtml(child, [], false)).join('');
  return `<article class="comment${reply ? ' reply' : ''}${orphan ? ' orphan' : ''}"
    data-comment-id="${comment.id}" data-parent-id="${Number(comment.parent_id) || 0}" data-depth="${reply ? 1 : 0}">
    <div class="comment-row">
      ${avatar(comment.user, '')}
      <div class="comment-body">
        <div class="comment-top"><b>${esc(comment.user)}</b>${followButton}<time>${timeAgo(comment.created_at)}</time></div>
        <p>${target}${commentContentHtml(comment.content)}</p>
        <button class="link-btn comment-like${comment.liked ? ' liked' : ''}" type="button"
          data-action="like-comment" data-id="${comment.id}"
          data-liked="${comment.liked ? 'true' : 'false'}"
          aria-label="${comment.liked ? '取消点赞评论' : '点赞评论'}">♥ <span>${fmtCount(comment.like_count)}</span></button>
        <button class="link-btn" type="button" data-action="reply-comment"
          data-id="${comment.id}" data-user="${esc(comment.user)}">回复</button>
        <button class="link-btn" type="button" data-action="report" data-type="comment"
          data-id="${comment.id}" data-label="评论">举报</button>
      </div>
    </div>
    ${nested ? `<div class="comment-replies" data-replies-of="${comment.id}">${nested}</div>` : ''}
  </article>`;
}

/* 评论分组：parent_id=0 为一级；其余挂到父评论下；父不在当前页的作为「孤儿回复」附在末尾。 */
function groupComments(items) {
  const list = (items || []).map((comment) => ({
    ...comment,
    id: Number(comment.id) || 0,
    parent_id: Number(comment.parent_id) || 0,
  }));
  const byId = new Map(list.map((comment) => [comment.id, comment]));
  const roots = [];
  const replies = new Map();
  const orphans = [];
  for (const comment of list) {
    const parentId = comment.parent_id;
    if (parentId > 0 && parentId !== comment.id && byId.has(parentId)) {
      const bucket = replies.get(parentId) || [];
      bucket.push(comment);
      replies.set(parentId, bucket);
    } else if (parentId > 0) {
      orphans.push(comment);
    } else {
      roots.push(comment);
    }
  }
  // 递归挂 children（最多 4 层）：只按 parent_id 建 childrenOf，再自顶向下 attach；
  // 否则 depth>=2 的回复（回复的回复）在渲染时被丢弃（用户实测「嵌套回复自己没显示」）。
  const childrenOf = new Map();
  for (const comment of list) {
    const pid = comment.parent_id;
    if (pid > 0 && pid !== comment.id && byId.has(pid)) {
      const bucket = childrenOf.get(pid) || [];
      bucket.push(comment);
      childrenOf.set(pid, bucket);
    }
  }
  const attach = (comment, depth) => {
    if (depth >= 4) return [];
    return (childrenOf.get(comment.id) || [])
      .map((child) => ({ ...child, children: attach(child, depth + 1) }));
  };
  for (const comment of list) {
    comment.children = attach(comment, 0);
  }
  return { roots, replies, orphans };
}

function commentListHtml(items) {
  const { roots, replies, orphans } = groupComments(items);
  if (!roots.length && !orphans.length) {
    return '<p class="hint" style="padding:14px 0">还没有评论，来抢沙发。</p>';
  }
  const body = roots.map((comment) => commentHtml(comment, [], false)).join('');
  if (!orphans.length) return body;
  const note = `<p class="hint orphan-note">以下 ${orphans.length} 条回复的原评论不在当前页（已翻页或未加载），无法嵌套显示。</p>`;
  return body + `<div class="comment-orphans">${note}${orphans
    .map((comment) => commentHtml(comment, [], true))
    .join('')}</div>`;
}

async function videoPage(route) {
  const id = Number(route.id);
  if (!id) return errorView(new ApiError(400, '视频 id 非法'));
  const [video, comments, , watchState] = await Promise.all([
    api(`/api/videos/${id}`),
    api(`/api/videos/${id}/comments?limit=50`),
    ensureUsers().catch(() => null),
    api(`/api/videos/${id}/watch-state`).catch(() => ({})),
    ensureTeenMode(),
  ]);
  const watched = watchState || {};
  const watchLater = Boolean(watched.watch_later);
  const user = userOf(video);
  state.lastVideo = video;
  const authorAvatar = user ? avatar(user.nickname, asset(user.avatar)) : avatar(video.author, '');
  const tags = (video.tags || [])
    .map((tag) => `<a class="tag" href="#/topic/${encodeURIComponent(tag)}">#${esc(tag)}</a>`)
    .join('');
  const commentItems = comments.items || [];
  const commentHtmlAll = commentListHtml(commentItems);
  const isMine = AUTH.user && video.author_id === Number(AUTH.user.id);
  const favorited = Boolean(video.favorited);
  // F14/P3-4：优先用后端 transcode_status（video_uploads）；旧接口没有该字段时按 published 兜底。
  const transcodeStatus = String(video.transcode_status
    || (video.status === 'published' ? 'done' : 'pending'));
  const transcodeLabel = transcodeStatus === 'failed' ? '转码失败'
    : (transcodeStatus === 'done' ? '转码完成' : '转码中');
  // BUG-2：详情页关注按钮需要作者维度的 is_following，不能总是画「关注」。
  const authorUser = isMine ? null : await api(`/api/users/${video.author_id}`).catch(() => null);
  const following = Boolean(authorUser && authorUser.is_following);

  return teenBannerHtml() + `<div class="detail">
    <button class="detail-back" type="button" data-action="back" aria-label="返回" title="返回">
      <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M15 5 8 12l7 7"/></svg>
    </button>
    <div class="player-wrap" id="playerWrap">
      <div class="player-stage">
      <video class="player" id="player" controls playsinline preload="metadata"
        data-resume="${Number(watched.progress_ms) || 0}"
        poster="${esc(asset(video.cover))}">
        <source src="${esc(asset(video.video))}" type="video/mp4">
      </video>
      <!-- H45 视频弹幕层：绝对定位盖在画面上，pointer-events:none 不挡播放器控件。 -->
      <div class="danmaku-layer" id="danmakuLayer" aria-hidden="true"></div>
      <!-- P2-3：自动播放被浏览器策略拦截时显示的显式入口，不静默失败。 -->
      <button class="autoplay-hint" id="autoplayHint" type="button" data-action="play-video" hidden>▶ 点击播放</button>
      <div class="player-fallback">视频暂时无法播放<br><span class="hint">请稍后重试，或浏览其他作品</span></div>
      </div>
      <!-- H45 视频弹幕：开关 + 输入发送。输入框始终显示，未登录发送时引导登录。 -->
      <div class="danmaku-bar">
        <button class="ghost-btn danmaku-toggle" type="button" id="danmakuToggle"
          data-action="danmaku-toggle" aria-pressed="true">弹幕 开</button>
        <form class="danmaku-form" id="danmakuForm" autocomplete="off">
          <input id="danmakuInput" type="text" maxlength="50"
            placeholder="${AUTH.user ? '发弹幕…' : '登录后发弹幕'}" aria-label="弹幕内容">
          <button class="primary-btn" type="submit">发送</button>
        </form>
      </div>
      <!-- BUG-2：倍速条与播放器同属 sticky 容器，滚动时整体固定，避免被视频盖住。 -->
      <div class="player-tools" id="playerTools">
        <div class="speed-group" role="group" aria-label="播放倍速">
          <span class="speed-label">倍速</span>
          ${SPEED_OPTIONS.map((value) => `<button class="speed-btn${value === savedSpeed() ? ' active' : ''}"
            type="button" data-action="speed" data-speed="${value}">${value}x</button>`).join('')}
        </div>
        <span class="resume-hint" id="resumeHint" hidden></span>
      </div>
    </div>
    <div class="detail-side">
      <div class="author-row">
        <a href="#/profile/${video.author_id}">${authorAvatar}</a>
        <div class="who"><b>${esc(video.author)}</b><span>@${esc(user ? user.username : 'user' + video.author_id)}</span></div>
        ${isMine ? '' : `${AUTH.user ? `<button class="ghost-btn" type="button" data-action="dm-open" data-id="${video.author_id}">私信</button>` : ''}
          <button class="ghost-btn" type="button" data-action="follow" data-id="${video.author_id}"
          data-following="${following ? 'true' : 'false'}">${following ? '已关注' : '关注'}</button>`}
      </div>
      ${isMine ? `<div class="owner-bar">
        <span class="hint">状态：${esc(video.status || 'published')}</span>
        <span class="hint" data-transcode-status="${transcodeStatus}">${transcodeLabel}</span>
        ${video.status === 'deleted'
          ? `<button class="primary-btn" type="button" data-action="restore-video" data-id="${video.id}">从回收站恢复</button>`
          : `<button class="ghost-btn" type="button" data-action="edit-video" data-id="${video.id}">编辑标题/标签</button>
             <button class="ghost-btn" type="button" data-action="delete-video" data-id="${video.id}">删除（7 天回收站）</button>`}
      </div>
      ${Number(state.editVideoId) === Number(video.id) ? `<form class="edit-form" id="editVideoForm" data-id="${video.id}">
        <label>标题 <input id="editVideoTitle" maxlength="100" value="${esc(video.title)}"></label>
        <label>标签（逗号分隔，1-5 个）<input id="editVideoTags" value="${esc((video.tags || []).join(','))}"></label>
        <div class="form-actions"><button class="primary-btn" type="submit">保存</button>
          <button class="ghost-btn" type="button" data-action="cancel-edit-video">取消</button></div>
      </form>` : ''}` : ''}
      <h1 class="detail-title">${video.kind === 'long' ? '<span class="kind-badge">长视频</span> ' : ''}${esc(video.title)}</h1>
      <p class="detail-desc">${esc(video.description)}</p>
      <div class="tags">${tags}</div>
      <div class="stat-row" data-video-id="${video.id}">
        <span><b data-play-count data-raw="${video.play_count}">${fmtCount(video.play_count)}</b>播放</span>
        <span><b data-like-count data-raw="${video.like_count}">${fmtCount(video.like_count)}</b>点赞</span>
        <span><b>${fmtCount(video.comment_count)}</b>评论</span>
        <span><b data-fav-count data-raw="${video.favorite_count}">${fmtCount(video.favorite_count)}</b>收藏</span>
      </div>
      <div class="action-row">
        <button class="action-btn${video.liked ? ' liked' : ''}" type="button" data-action="like" data-id="${video.id}">
          ♥ <span data-like-count data-raw="${video.like_count}">${fmtCount(video.like_count)}</span>
        </button>
        <button class="action-btn" type="button" data-action="focus-comment">评论 <span data-comment-total>${commentItems.length}</span></button>
        <button class="action-btn${favorited ? ' liked' : ''}" type="button" data-action="favorite"
          data-id="${video.id}" data-favorited="${favorited ? 'true' : 'false'}">
          ${favorited ? '★ 已收藏' : '☆ 收藏'}
        </button>
        <button class="action-btn" type="button" data-action="collection-pick" data-id="${video.id}">＋ 加入合集</button>
        <button class="action-btn" type="button" data-action="share" data-id="${video.id}">↗ 分享</button>
        <button class="action-btn${watchLater ? ' liked' : ''}" type="button" data-action="watch-later"
          data-id="${video.id}" data-saved="${watchLater ? 'true' : 'false'}">${watchLater ? '✓ 已加稍后再看' : '＋ 稍后再看'}</button>
        <button class="action-btn" type="button" data-action="report" data-type="video"
          data-id="${video.id}" data-label="${esc(video.title)}">⚑ 举报</button>
      </div>
      <section>
        <h2 class="section-title" style="margin:16px 0 10px">评论 <span data-comment-total>${commentItems.length}</span></h2>
        ${AUTH.user ? `<span id="commentFormAnchor" hidden></span><form class="comment-form" id="commentForm">
          <input id="commentInput" type="text" maxlength="200"
            placeholder="${state.replyTo ? '回复 @' + esc(state.replyUser) : '说点什么…'}" autocomplete="off">
          <span class="comment-count" id="commentCount" title="最多 200 字" aria-live="polite">0/200</span>
          <button class="ghost-btn" type="button" id="cancelReplyBtn" data-action="cancel-reply"${state.replyTo ? '' : ' hidden'}>取消回复</button>
          <button class="primary-btn" type="submit">发送</button>
        </form>` : `<p class="hint" style="padding:10px 0">登录后才能发表评论。<a class="link-btn" href="#/login">去登录</a></p>`}
        <div class="comments" id="commentList" style="margin-top:6px">${commentHtmlAll}</div>
      </section>
    </div>
  </div>`;
}

async function likeVideo(button) {
  // P2-4：游客点赞先登录，redirect 带上当前视频路径，登录后回到原页不丢上下文。
  if (!AUTH.token) { toast('请先登录'); location.hash = loginRedirectHash(); return; }
  const id = button.dataset.id;
  const liked = button.classList.contains('liked');
  const counters = $$('[data-like-count]');
  const counter = button.querySelector('[data-like-count]');
  const before = counters.length ? Number(counters[0].dataset.raw || 0) : 0;
  const paint = (value) => counters.forEach((node) => {
    node.dataset.raw = String(value);
    node.textContent = fmtCount(value);
  });
  button.disabled = true;
  // 乐观更新：先动 UI，请求失败再回滚（BUG-1）。
  button.classList.toggle('liked', !liked);
  paint(Math.max(0, before + (liked ? -1 : 1)));
  try {
    const data = await api(`/api/videos/${id}/like`, { method: liked ? 'DELETE' : 'POST' });
    if (data && typeof data.like_count === 'number') {
      paint(data.like_count);
      // H38：同步 feed 缓存，goBack 复用 state.feed.items 时列表数字不落后。
      const cached = state.feed.items.find((v) => Number(v.id) === Number(id));
      if (cached) cached.like_count = Number(data.like_count);
    }
    toast(liked ? '已取消点赞' : '点赞成功', 'ok');
  } catch (error) {
    button.classList.toggle('liked', liked);
    paint(before);
    toast('点赞失败：' + error.message, 'err');
  } finally {
    button.disabled = false;
  }
}

/// P3-1：同步粉丝数——搜索卡按卡片 scoped 定位，主页仍取页面级第一个，避免多卡时误改。
function updateFollowFans(button, delta) {
  const card = button.closest('.result-card');
  const fans = card ? card.querySelector('[data-follower-count]') : $('[data-follower-count]');
  if (!fans) return;
  const before = Number(fans.dataset.raw || 0);
  const next = Math.max(0, before + Number(delta || 0));
  fans.dataset.raw = String(next);
  fans.textContent = fmtCount(next) + (card ? ' 粉丝' : '');
  const followee = Number(button.dataset.id) || 0;
  if (followee > 0 && state.userStats) state.userStats.set(followee, next);
}

async function followUser(button) {
  if (!AUTH.token) { toast('请先登录'); location.hash = loginRedirectHash(); return; }
  const followee = Number(button.dataset.id);
  if (!followee) return;
  if (followee === meId()) {
    toast('不能关注自己');
    return;
  }
  const following = button.dataset.following === 'true';
  button.disabled = true;
  try {
    if (following) {
      await api(`/api/users/${meId()}/follow?followee_id=${followee}`, { method: 'DELETE' });
      button.dataset.following = 'false';
      button.textContent = '关注';
      button.classList.remove('done');
    } else {
      await api(`/api/users/${meId()}/follow?followee_id=${followee}`, { method: 'POST' });
      button.dataset.following = 'true';
      button.textContent = '已关注';
      button.classList.add('done');
    }
    updateFollowFans(button, following ? -1 : 1);
    toast(following ? '已取消关注' : '关注成功', 'ok');
  } catch (error) {
    toast((following ? '取消关注失败：' : '关注失败：') + error.message, 'err');
  } finally {
    button.disabled = false;
  }
}

async function toggleFavorite(button) {
  // H39：与点赞/关注一致，登录后回到当前视频，不再统一丢回首页。
  if (!AUTH.token) { toast('请先登录'); location.hash = loginRedirectHash(); return; }
  const id = button.dataset.id;
  const wasFavorited = button.dataset.favorited === 'true';
  button.disabled = true;
  try {
    const data = await api(`/api/videos/${id}/favorite`, {
      method: wasFavorited ? 'DELETE' : 'POST',
    });
    const now = !wasFavorited;
    button.dataset.favorited = String(now);
    button.classList.toggle('liked', now);
    button.textContent = now ? '★ 已收藏' : '☆ 收藏';
    const counter = document.querySelector('[data-fav-count]');
    if (counter && typeof data.favorite_count === 'number') {
      counter.dataset.raw = String(data.favorite_count);
      counter.textContent = fmtCount(data.favorite_count);
    }
    toast(now ? '收藏成功' : '已取消收藏', 'ok');
  } catch (error) {
    toast('收藏失败：' + error.message, 'err');
  } finally {
    button.disabled = false;
  }
}

function copyText(text) {
  if (navigator.clipboard && navigator.clipboard.writeText) {
    return navigator.clipboard.writeText(text);
  }
  const area = document.createElement('textarea');
  area.value = text;
  area.style.cssText = 'position:fixed;opacity:0;left:-999px';
  document.body.appendChild(area);
  area.select();
  try { document.execCommand('copy'); } catch (error) { /* 忽略 */ }
  area.remove();
  return Promise.resolve();
}

async function shareVideo(id) {
  // F5：站内转发需要真实视频标题与作者；详情页已缓存，直接打开分享时再查一次。
  let video = state.lastVideo && Number(state.lastVideo.id) === Number(id)
    ? state.lastVideo : null;
  if (!video) {
    try { video = await api(`/api/videos/${id}`); } catch { video = null; }
  }
  const url = `${location.origin}${location.pathname}#/video/${id}`;
  const title = (video && video.title) || document.title || '抖音视频';
  const authorId = Number(video && video.author_id) || 0;
  // P2-5：站内转发对游客也可见（否则文案承诺的入口在游客态直接消失）；
  // 游客点击时先登录并回到原视频，登录后再转发。
  const canForward = authorId > 0;
  closeModal();
  const backdrop = document.createElement('div');
  backdrop.id = 'reportModal';
  backdrop.style.cssText = 'position:fixed;inset:0;z-index:99;background:rgba(0,0,0,.65);display:flex;align-items:flex-end;justify-content:center;padding:18px';
  backdrop.innerHTML = `<div class="share-sheet" role="dialog" aria-label="分享视频">
    <h2>分享视频</h2>
    <p class="share-url">${esc(url)}</p>
    <div class="share-actions">
      <button class="primary-btn" type="button" data-share="link">复制链接</button>
      <button class="ghost-btn" type="button" data-share="text">复制文案</button>
      ${canForward ? '<button class="ghost-btn" type="button" data-share="dm">站内转发</button>' : ''}
      <button class="ghost-btn" type="button" data-share="native">系统分享</button>
      <button class="ghost-btn" type="button" data-share="cancel">取消</button>
    </div>
    <p class="hint">分享链接可直接在浏览器打开；站内转发会打开与作者的私信并预填文案。</p>
  </div>`;
  document.body.appendChild(backdrop);
  backdrop.addEventListener('click', (event) => {
    const button = event.target.closest('[data-share]');
    if (!button || button === backdrop) {
      if (event.target === backdrop) closeModal();
      return;
    }
    const mode = button.dataset.share;
    if (mode === 'cancel') { closeModal(); return; }
    if (mode === 'dm') {
      if (!AUTH.user) {
        closeModal();
        toast('登录后可转发给作者');
        location.hash = loginRedirectHash();
        return;
      }
      if (authorId === Number(AUTH.user.id)) {
        closeModal();
        toast('这是你自己的作品，可用复制链接分享');
        return;
      }
      const text = `分享视频：${title} ${url}`;
      state.msgTab = 'dm';
      state.dmPeer = authorId;
      state.dmPeerUser = null;
      state.dmMessages = [];
      state.dmDraft = text;
      closeModal();
      location.hash = `#/messages?dm=${authorId}&text=${encodeURIComponent(text)}`;
      return;
    }
    if (mode === 'native') {
      const shareText = `${title} ${url}`;
      // P3-2：不支持 Web Share 的浏览器（多数桌面端/无头环境）也要给明确反馈。
      if (typeof navigator.share !== 'function') {
        closeModal();
        copyText(shareText).then(
          () => toast('当前浏览器不支持系统分享，已复制链接，可直接粘贴分享', 'ok'),
          () => toast('当前浏览器不支持系统分享', 'err'));
        return;
      }
      let pending;
      try {
        pending = navigator.share({ title, text: shareText, url });
      } catch (error) {
        pending = Promise.reject(error);
      }
      closeModal();
      Promise.resolve(pending).then(
        () => toast('已调起系统分享', 'ok'),
        (error) => {
          // 用户主动取消不算失败；其它错误回退复制链接，保证还有可用的分享路径。
          if (error && error.name === 'AbortError') {
            toast('已取消系统分享');
            return;
          }
          copyText(shareText).then(
            () => toast('系统分享不可用，已复制链接，可直接粘贴分享', 'err'),
            () => toast('系统分享不可用', 'err'));
        });
      return;
    }
    const payload = mode === 'text' ? `${title} ${url}` : url;
    copyText(payload).then(() => {
      toast(mode === 'text' ? '文案已复制' : '链接已复制', 'ok');
      closeModal();
    }, () => toast(url));
  });
}

/* BUG-4：评论字数实时计数，达到 200 上限时高亮提示，避免静默截断。 */
function setupCommentCounter() {
  const input = $('#commentInput');
  const count = $('#commentCount');
  if (!input || !count) return;
  const paint = () => {
    const n = Array.from(input.value).length;
    count.textContent = `${n}/200`;
    count.classList.toggle('limit', n >= 200);
    count.title = n >= 200 ? '已达 200 字上限，超出部分会被截断' : `最多 200 字，还可输入 ${200 - n} 字`;
  };
  input.addEventListener('input', paint);
  paint();
}

/* 回复态与输入框联动：更新 placeholder / 取消按钮，并滚动聚焦到输入框。 */
function syncReplyComposer(focus) {
  const input = $('#commentInput');
  if (!input) return;
  input.placeholder = state.replyTo ? `回复 @${state.replyUser}` : '说点什么…';
  const cancel = $('#cancelReplyBtn');
  if (cancel) cancel.hidden = !state.replyTo;
  // BUG-7：回复框内联到被回复评论下方；取消/发送后回到评论区顶部的锚点。
  const form = $('#commentForm');
  const anchor = $('#commentFormAnchor');
  const target = state.replyTo
    ? document.querySelector(`.comment[data-comment-id="${Number(state.replyTo)}"]`)
    : null;
  if (form && anchor) {
    if (target) {
      const body = target.querySelector('.comment-body') || target;
      if (form.parentElement !== body) {
        form.classList.add('inline-reply');
        body.append(form);
      }
    } else {
      form.classList.remove('inline-reply');
      if (anchor.nextElementSibling !== form) anchor.after(form);
    }
  }
  if (focus) {
    if (target) {
      target.scrollIntoView({ block: 'center', behavior: 'smooth' });
    } else {
      input.scrollIntoView({ block: 'center', behavior: 'smooth' });
    }
    input.focus({ preventScroll: true });
  }
}

function highlightComment(id) {
  const node = document.querySelector(`.comment[data-comment-id="${Number(id)}"]`);
  if (!node) return;
  node.classList.add('just-added');
  node.scrollIntoView({ block: 'center', behavior: 'smooth' });
  window.setTimeout(() => node.classList.remove('just-added'), 1500);
}

/* 局部刷新评论列表：保持嵌套结构，不重载播放器、不丢滚动位置。 */
async function refreshComments(highlightId = 0) {
  const videoId = Number(state.route && state.route.id);
  if (!videoId) return;
  // BUG-7：刷新列表会重建评论 DOM，先把内联回复框移回锚点，避免被一起清掉。
  const form = $('#commentForm');
  const anchor = $('#commentFormAnchor');
  if (form && anchor && form.closest('#commentList')) {
    form.classList.remove('inline-reply');
    anchor.after(form);
  }
  try {
    const data = await api(`/api/videos/${videoId}/comments?limit=50`);
    const items = data.items || [];
    const list = $('#commentList');
    if (list) list.innerHTML = commentListHtml(items);
    $$('[data-comment-total]').forEach((node) => {
      node.textContent = String(items.length);
    });
    if (highlightId) highlightComment(highlightId);
  } catch (error) {
    toast('评论刷新失败：' + error.message, 'err');
  }
}

async function submitComment(form) {
  const input = $('#commentInput');
  if (!input) return;
  let content = input.value.trim();
  if (!content) { toast('评论不能为空', 'err'); return; }
  // BUG-4：粘贴/脚本绕过 maxlength 时也明确提示并截断到 200 字，不静默丢内容。
  const chars = Array.from(content);
  let truncated = false;
  if (chars.length > 200) {
    content = chars.slice(0, 200).join('');
    input.value = content;
    input.dispatchEvent(new Event('input', { bubbles: true }));
    truncated = true;
    toast('评论最多 200 字，已自动截断并显示计数', 'err');
  }
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  const videoId = Number(state.route && state.route.id);
  const button = form.querySelector('button[type="submit"]');
  if (button) { button.disabled = true; button.textContent = '发送中…'; }
  try {
    const body = { content };
    if (state.replyTo) body.reply_to = state.replyTo;
    const data = await api(`/api/videos/${videoId}/comments`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    });
    input.value = '';
    input.dispatchEvent(new Event('input', { bubbles: true }));
    const newId = data && data.comment ? Number(data.comment.id) : 0;
    state.replyTo = 0;
    state.replyUser = '';
    syncReplyComposer(false);
    toast(data.deduplicated
      ? '60 秒内重复评论已去重'
      : (truncated ? '评论成功（超长部分已截断到 200 字）' : '评论成功'), 'ok');
    await refreshComments(newId);
  } catch (error) {
    toast('评论失败：' + error.message, 'err');
  } finally {
    if (button) { button.disabled = false; button.textContent = '发送'; }
  }
}

/* ---------------- 个人主页 ---------------- */

async function profilePage(route) {
  const id = Number(route.id) || meId();
  // BUG-8：未登录访问「我」统一跳登录页（公开主页 #/profile/<id> 不受影响）。
  if (!id) {
    location.hash = '#/login';
    return loginPrompt('登录后查看个人主页');
  }
  const isMe = Boolean(AUTH.user) && id === meId();
  // BUG-12：先探测管理员身份，普通用户不显示「审核后台」入口。
  if (isMe && AUTH.token) {
    try {
      const who = await api('/api/admin/whoami');
      state.isAdmin = Boolean(who.is_admin);
    } catch {
      state.isAdmin = false;
    }
  }
  if (!isMe && AUTH.token) {
    try {
      const blocked = await api('/api/users/me/blocks');
      state.blockedIds = (blocked.items || []).map((user) => Number(user.id));
    } catch { /* 黑名单查询失败不影响主页 */ }
  }
  const [user, stats] = await Promise.all([
    api(`/api/users/${id}`),
    api(`/api/users/${id}/stats`),
  ]);
  let works = [];
  let likesPrivate = false;
  if (state.profileTab === 'favorites' && isMe && AUTH.token) {
    const data = await api('/api/users/me/favorites?limit=60');
    works = data.items || [];
  } else if (state.profileTab === 'likes') {
    try {
      const data = await api(`/api/users/${id}/likes?limit=60`);
      works = data.items || [];
    } catch (error) {
      likesPrivate = error.status === 403;
      works = [];
    }
  } else {
    try {
      const data = await api(`/api/users/${id}/videos?limit=60`);
      works = data.items || [];
    } catch (error) {
      works = [];
    }
  }
  // H48：他人主页只读展示其合集列表（本人走 #/collections 管理页）。
  let theirCollections = [];
  if (!isMe) {
    try {
      const data = await api(`/api/collections?user_id=${id}`);
      theirCollections = data.items || [];
    } catch {
      theirCollections = [];
    }
  }
  const canPin = isMe && state.profileTab === 'works';
  // BUG-4：主页卡片必须有标题/作者/时长/播放量，封面固定 16:9，不再只画一个小图。
  const grid = works.map((video) => `<article class="work-card">
      <a class="work" href="#/video/${video.id}" aria-label="${esc(video.title)}">
        <img src="${esc(asset(video.cover))}" alt="${esc(video.title)}" loading="lazy" onerror="this.style.opacity=0">
        ${video.kind === 'long' ? '<span class="kind-badge cover-kind">长视频</span>' : ''}
        <span class="duration">${fmtDuration(video.duration_ms)}</span>
        ${video.pinned ? '<span class="pin-badge">置顶</span>' : ''}
      </a>
      <div class="work-body">
        <h3 class="work-title"><a href="#/video/${video.id}">${esc(video.title)}</a></h3>
        <div class="work-meta">
          <span>${esc(video.author || user.nickname)}</span>
          <span>♥ ${fmtCount(video.like_count)}</span>
          <span>▶ ${fmtCount(video.play_count)}</span>
        </div>
        ${canPin ? `<button class="work-pin" type="button" data-action="${video.pinned ? 'unpin-video' : 'pin-video'}" data-id="${video.id}">${video.pinned ? '取消置顶' : '置顶'}</button>` : ''}
      </div>
    </article>`).join('');

  const editForm = isMe && state.editingProfile ? `<form class="edit-form" id="editProfileForm">
      <label>昵称 <input id="editNickname" maxlength="20" value="${esc(user.nickname)}"></label>
      <label>头像地址 <input id="editAvatar" maxlength="300" value="${esc(user.avatar)}" placeholder="media/avatars/u01.png"></label>
      <label>简介 <textarea id="editBio" maxlength="200" rows="3">${esc(user.bio)}</textarea></label>
      <div class="form-actions"><button class="primary-btn" type="submit">保存</button>
        <button class="ghost-btn" type="button" data-action="edit-cancel">取消</button></div>
    </form>` : '';

  const tabs = `<div class="seg profile-seg">
      <button class="${state.profileTab === 'works' ? 'active' : ''}" type="button" data-action="profile-tab" data-tab="works">作品</button>
      <button class="${state.profileTab === 'likes' ? 'active' : ''}" type="button" data-action="profile-tab" data-tab="likes">喜欢</button>
      ${isMe ? `<button class="${state.profileTab === 'favorites' ? 'active' : ''}" type="button" data-action="profile-tab" data-tab="favorites">收藏</button>` : ''}
    </div>`;

  const emptyText = state.profileTab === 'likes'
    ? (likesPrivate ? '' : emptyView('心', '还没有喜欢的作品', '在视频详情页点「喜欢」就会出现在这里。', ''))
    : emptyView('作', state.profileTab === 'favorites' ? '还没有收藏' : '还没有作品',
        state.profileTab === 'favorites' ? '在视频详情页点「收藏」，就会出现在这里。' : '这个账号还没有发布视频。', '');
  const listNote = state.profileTab === 'favorites'
    ? '收藏按收藏时间倒序；仅自己可见。'
    : state.profileTab === 'likes'
      ? '喜欢按时间倒序；可在设置里关闭公开。'
      : '作品按「置顶 → 最新」排序；私密作品仅自己可见。';
  const bodyBlock = likesPrivate
    ? emptyView('锁', '喜欢列表已设为私密', '该用户把「喜欢」设为仅自己可见。', '')
    : (works.length ? `<div class="works-grid">${grid}</div>` : emptyText);

  return `<div class="profile-head">
      ${avatar(user.nickname, asset(user.avatar))}
      <div class="profile-info">
        <h1>${esc(user.nickname)}</h1>
        <p class="handle">@${esc(user.username)} · ${esc(user.status === 'active' ? '正常' : user.status)}</p>
        <p class="bio">${esc(user.bio || '这个人很懒，什么都没写。')}</p>
      </div>
    </div>
    ${editForm}
    <div class="profile-stats">
      <div class="profile-stat"><b>${works.length}</b><span>${state.profileTab === 'favorites' ? '收藏' : state.profileTab === 'likes' ? '喜欢' : '作品'}</span></div>
      <div class="profile-stat"><b>${fmtCount(stats.likes)}</b><span>获赞</span></div>
      <a class="profile-stat" href="#/relations/${id}?type=followers" style="text-decoration:none;color:inherit"><b data-follower-count data-raw="${stats.followers}">${fmtCount(stats.followers)}</b><span>粉丝</span></a>
      <a class="profile-stat" href="#/relations/${id}?type=following" style="text-decoration:none;color:inherit"><b>${fmtCount(stats.following)}</b><span>关注</span></a>
    </div>
    <div class="profile-actions">
      ${isMe
        ? `<a class="ghost-btn" href="#/creator-stats">数据中心</a>
           <a class="ghost-btn" href="#/collections">合集</a>
           <a class="ghost-btn" href="#/history">观看历史</a>
           <a class="ghost-btn" href="#/live">直播</a>
           <a class="ghost-btn" href="#/history?tab=later">稍后再看</a>
           <a class="ghost-btn" href="#/settings">设置</a>
           <a class="ghost-btn" href="#/notify-settings">通知设置</a>
           <a class="ghost-btn" href="#/drafts">草稿箱</a>
           <a class="ghost-btn" href="#/recycle">回收站</a>
           ${state.isAdmin ? '<a class="ghost-btn" href="#/admin/review">审核后台</a>' : ''}
           <button class="ghost-btn" type="button" data-action="edit-profile">编辑资料</button>
           <button class="ghost-btn" type="button" data-action="logout">退出登录</button>`
        : `<button class="primary-btn" type="button" data-action="follow" data-id="${id}"
             data-following="${user.is_following ? 'true' : 'false'}">${user.is_following ? '已关注' : '关注'}</button>
            ${AUTH.user ? `<button class="ghost-btn" type="button" data-action="dm-open" data-id="${id}">私信</button>` : ''}
           <button class="ghost-btn" type="button" data-action="block" data-id="${id}"
             data-blocked="${state.blockedIds.includes(Number(id)) ? 'true' : 'false'}">${state.blockedIds.includes(Number(id)) ? '取消拉黑' : '拉黑'}</button>`}
      <button class="ghost-btn" type="button" data-action="profile-share" data-id="${id}">分享主页</button>
    </div>
    ${tabs}
    ${bodyBlock}
    ${isMe ? '' : `<section class="collection-block">
      <h2 class="section-title">TA 的合集</h2>
      ${theirCollections.length
        ? `<div class="collection-grid">${theirCollections.map(collectionCard).join('')}</div>`
        : '<p class="hint collection-empty">还没有公开合集。</p>'}
    </section>`}
    <p style="text-align:center;color:#999;font-size:12px;margin:16px 0">${listNote}</p>`;
}

/* ---------------- 视频合集（H48） ---------------- */

/// H48：合集卡片（我的合集 / 他人主页共用）。cover 已由后端回退首个视频封面。
/// H49：options.deletable=true 时右上角加「删除」（仅我的合集页）。
/// 卡片本身是 <a>，按钮必须放在外层容器里，避免 <a> 内嵌 <button> 的非法结构。
function collectionCard(item, options = {}) {
  const count = Number(item.video_count) || 0;
  const cover = item.cover
    ? `<img src="${esc(asset(item.cover))}" alt="${esc(item.title)}" loading="lazy" onerror="this.style.opacity=0">`
    : '<span class="collection-cover-empty">集</span>';
  const card = `<a class="collection-card" href="#/collection/${Number(item.id) || 0}">
      <span class="collection-cover">${cover}</span>
      <span class="collection-body">
        <b class="collection-title">${esc(item.title)}</b>
        <span class="collection-meta">${count} 个视频</span>
        <span class="collection-desc">${esc(item.description || '暂无描述')}</span>
      </span>
    </a>`;
  if (!options.deletable) return card;
  return `<div class="collection-card-wrap">${card}
      <button class="collection-delete" type="button" data-action="collection-delete"
        data-id="${Number(item.id) || 0}" data-title="${esc(item.title)}"
        aria-label="删除合集 ${esc(item.title)}">删除</button>
    </div>`;
}

/// H48：我的合集页（仅本人；他人看其主页的只读合集区）。
async function collectionsPage() {
  if (!AUTH.token || !AUTH.user) return loginPrompt('登录后管理我的合集');
  const data = await api(`/api/collections?user_id=${meId()}`);
  const items = data.items || [];
  const form = state.collectionFormOpen ? `<form class="edit-form collection-form" id="collectionCreateForm">
      <label>合集标题（1-30 字）<input id="collectionTitle" maxlength="30" placeholder="例如：通勤必看"></label>
      <label>描述（可选，≤200 字）<textarea id="collectionDesc" maxlength="200" rows="2" placeholder="这个合集收录什么？"></textarea></label>
      <div class="form-actions"><button class="primary-btn" type="submit">创建合集</button>
        <button class="ghost-btn" type="button" data-action="collection-new-cancel">取消</button></div>
    </form>` : '';
  return `<div class="page-head collection-page-head">
      <div><h1>我的合集</h1><p>把多个视频整理成有序列表；他人可以只读浏览。</p></div>
      <button class="primary-btn" type="button" data-action="collection-new">新建合集</button>
    </div>
    ${form}
    ${items.length
      ? `<div class="collection-grid">${items.map((item) => collectionCard(item, { deletable: true })).join('')}</div>`
      : emptyView('集', '还没有合集', '点「新建合集」，或在任意视频详情页点「加入合集」。', '')}`;
}

/// H48：合集详情页。视频网格点封面进详情页播放；owner 可「移出合集」。
async function collectionPage(route) {
  const id = Number(route.id);
  if (!id) return errorView(new ApiError(400, '合集 id 非法'));
  const data = await api(`/api/collections/${id}`);
  const collection = data.collection || {};
  const videos = data.videos || [];
  const isOwner = Boolean(data.is_owner);
  const owner = data.owner || {};
  const ownerName = owner.nickname || `用户${Number(collection.user_id) || 0}`;
  // H49：owner 可见删除入口；deleteCollection 带二次确认。
  const deleteButton = isOwner
    ? `<button class="ghost-btn danger-btn collection-delete-detail" type="button"
        data-action="collection-delete" data-id="${Number(collection.id) || 0}"
        data-title="${esc(collection.title || '')}" data-redirect="1">删除合集</button>`
    : '';
  const grid = videos.map((video) => `<article class="work-card">
      <a class="work" href="#/video/${video.id}" aria-label="${esc(video.title)}">
        <img src="${esc(asset(video.cover))}" alt="${esc(video.title)}" loading="lazy" onerror="this.style.opacity=0">
        ${video.kind === 'long' ? '<span class="kind-badge cover-kind">长视频</span>' : ''}
        <span class="duration">${fmtDuration(video.duration_ms)}</span>
      </a>
      <div class="work-body">
        <h3 class="work-title"><a href="#/video/${video.id}">${esc(video.title)}</a></h3>
        <div class="work-meta"><span>${esc(video.author || '')}</span><span>▶ ${fmtCount(video.play_count)}</span></div>
        ${isOwner ? `<button class="work-pin" type="button" data-action="collection-remove"
          data-id="${Number(collection.id) || 0}" data-video="${video.id}">移出合集</button>` : ''}
      </div>
    </article>`).join('');
  return `<div class="collection-head">
      <button class="creator-back collection-back" type="button" data-action="back">‹ 返回</button>
      <h1>${esc(collection.title || '合集')}</h1>
      <p class="collection-owner"><a href="#/profile/${Number(collection.user_id) || 0}">@${esc(ownerName)}</a>
        · ${Number(collection.video_count) || videos.length} 个视频</p>
      <p class="collection-detaildesc">${esc(collection.description || '这个合集还没有描述。')}</p>
      ${deleteButton}
    </div>
    ${videos.length
      ? `<div class="works-grid">${grid}</div>`
      : emptyView('集', '合集还是空的', isOwner ? '去任意视频详情页点「加入合集」。' : '作者还没有往合集里添加视频。', '')}`;
}

/// H48：视频详情页「加入合集」弹窗；无合集时引导去新建。
async function openCollectionPicker(videoId) {
  if (!AUTH.token || !AUTH.user) {
    state.loginNotice = '请先登录后再加入合集。';
    location.hash = '#/login';
    return;
  }
  closeModal();
  let items = [];
  try {
    const data = await api(`/api/collections?user_id=${meId()}`);
    items = data.items || [];
  } catch (error) {
    toast('合集加载失败：' + error.message, 'err');
    return;
  }
  const list = items.length
    ? items.map((item) => `<button class="collection-pick-row" type="button"
        data-action="collection-add" data-id="${Number(item.id) || 0}" data-video="${Number(videoId) || 0}">
        <b>${esc(item.title)}</b><span>${Number(item.video_count) || 0} 个视频</span>
      </button>`).join('')
    : '<p class="hint">还没有合集，先新建一个再来收录。<a class="link-btn" href="#/collections">去新建</a></p>';
  const backdrop = document.createElement('div');
  backdrop.id = 'collectionPickerModal';
  backdrop.className = 'modal-backdrop';
  backdrop.innerHTML = `<div class="modal-card">
      <h2>加入合集</h2>
      <p class="hint">选择要收录这个视频的合集；重复加入不会产生重复项。</p>
      <div class="collection-pick-list">${list}</div>
      <div class="form-actions"><button class="ghost-btn" type="button" data-action="collection-pick-close">关闭</button></div>
    </div>`;
  document.body.appendChild(backdrop);
}

async function addToCollection(collectionId, videoId, button) {
  if (!collectionId || !videoId) return;
  if (button) button.disabled = true;
  try {
    const data = await api(`/api/collections/${collectionId}/videos`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ video_id: Number(videoId) }),
    });
    closeModal();
    toast(data.added ? '已加入合集' : '这个视频已经在合集里了', 'ok');
  } catch (error) {
    if (button) button.disabled = false;
    toast('加入失败：' + error.message, 'err');
  }
}

async function createCollection(form) {
  const title = (form.querySelector('#collectionTitle')?.value || '').trim();
  const description = (form.querySelector('#collectionDesc')?.value || '').trim();
  const length = Array.from(title).length;
  if (length < 1 || length > 30) {
    toast('合集标题需 1-30 个字符', 'err');
    return;
  }
  const button = form.querySelector('button[type="submit"]');
  if (button) button.disabled = true;
  try {
    const data = await api('/api/collections', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ title, description }),
    });
    state.collectionFormOpen = false;
    toast('合集已创建', 'ok');
    location.hash = `#/collection/${data.collection.id}`;
  } catch (error) {
    if (button) button.disabled = false;
    toast('创建失败：' + error.message, 'err');
  }
}

async function removeFromCollection(collectionId, videoId) {
  if (!collectionId || !videoId) return;
  try {
    await api(`/api/collections/${collectionId}/videos/${videoId}`, { method: 'DELETE' });
    toast('已移出合集', 'ok');
    await render();
  } catch (error) {
    toast('移出失败：' + error.message, 'err');
  }
}

/// H49：删除合集（仅 owner）。二次确认后 DELETE，成功回列表页。
/// 合集内视频只解除收录，视频本身不删除（与服务端语义一致）。
async function deleteCollection(collectionId, title, redirect) {
  if (!collectionId) return;
  const name = String(title || '') || `#${collectionId}`;
  if (!window.confirm(`确认删除合集「${name}」？合集里的视频不会被删除。`)) return;
  try {
    await api(`/api/collections/${collectionId}`, { method: 'DELETE' });
    toast('合集已删除', 'ok');
    if (redirect) {
      location.hash = '#/collections';
    } else {
      await render();
    }
  } catch (error) {
    toast('删除失败：' + error.message, 'err');
  }
}

/* ---------------- 创作者数据中心（H46） ---------------- */

/// H46：本人数据中心。数据全部来自 GET /api/users/me/stats；只读，不接受 user id，
/// 因此不存在查看他人数据的入口（未登录只给登录引导）。
async function creatorStatsPage() {
  if (!AUTH.token || !AUTH.user) {
    return loginPrompt('登录后查看数据中心');
  }
  const data = await api('/api/users/me/stats');
  const summary = data.summary || {};
  const trend = Array.isArray(data.trend) ? data.trend : [];
  const topVideos = Array.isArray(data.top_videos) ? data.top_videos : [];
  const cards = [
    ['views', '播放', summary.total_views, '累计播放'],
    ['likes', '点赞', summary.total_likes, '累计获赞'],
    ['followers', '粉丝', summary.followers, '粉丝总数'],
    ['videos', '作品', summary.videos, '已发布'],
  ].map(([key, label, value, note]) => `<div class="creator-stat">
      <b data-stat="${key}">${fmtCount(value)}</b><span>${label}</span><em>${note}</em>
    </div>`).join('');
  const maxViews = Math.max(1, ...trend.map((day) => Number(day.views) || 0));
  const bars = trend.map((day) => {
    const views = Number(day.views) || 0;
    const likes = Number(day.likes) || 0;
    const height = views <= 0 ? 2 : Math.max(6, Math.round((views / maxViews) * 100));
    const label = String(day.date || '').slice(5);
    return `<div class="trend-col" title="${esc(day.date)} 播放 ${views} / 点赞 ${likes}">
        <span class="trend-value">${fmtCount(views)}</span>
        <div class="trend-track"><b class="trend-fill" style="height:${height}%"></b></div>
        <span class="trend-label">${esc(label)}</span>
      </div>`;
  }).join('');
  const top = topVideos.map((video, index) => `<a class="top-video-item" href="#/video/${Number(video.id) || 0}">
      <span class="top-rank ${index < 3 ? 'hot' : ''}">${index + 1}</span>
      <img class="top-cover" src="${esc(asset(video.cover))}" alt="" loading="lazy" onerror="this.style.opacity=0">
      <span class="top-body"><b>${esc(video.title || '未命名作品')}</b>
        <em>▶ ${fmtCount(video.view_count)} · ♥ ${fmtCount(video.like_count)}</em></span>
    </a>`).join('');
  return `<div class="creator-head">
      <a class="creator-back" href="#/profile/${meId()}">‹ 返回主页</a>
      <h1>数据中心</h1>
      <p class="hint">仅本人可见 · 最近 7 天按服务器本地日期统计</p>
    </div>
    <div class="creator-cards">${cards}</div>
    <section class="creator-panel">
      <div class="creator-panel-head"><h2>最近 7 天播放趋势</h2><span>播放次数</span></div>
      <div class="trend-chart">${bars || '<p class="hint">暂无趋势数据</p>'}</div>
      <p class="creator-note">播放趋势来自 /api/events 的 play 埋点；未埋点的日期显示 0（videos.play_count 只有累计值，无法回溯历史每日播放）。</p>
    </section>
    <section class="creator-panel">
      <div class="creator-panel-head"><h2>作品播放 Top 5</h2><span>按累计播放量</span></div>
      ${top || emptyView('作', '还没有已发布作品', '发布作品后这里会出现播放排行榜。', '')}
    </section>`;
}

/* ---------------- 本轮（C）：设置页 / 关系列表 / 管理后台 ---------------- */

const VISIBILITY_LABEL = { public: '公开', followers: '仅粉丝', private: '私密' };

function fmtDateTime(seconds) {
  if (!seconds) return '—';
  return new Date(seconds * 1000).toLocaleString('zh-CN', { hour12: false });
}

function panelStyle() {
  // BUG-7：卡片必须跟随主题变量；原先硬编码 #fff 导致夜间模式白底白字（1.11:1）。
  return 'background:var(--card);color:var(--text);border:1px solid var(--line);border-radius:12px;padding:14px 16px;margin:12px 0;box-shadow:0 1px 3px rgba(0,0,0,.06)';
}

/* ---------------- H86：竖屏模式（手机版）偏好 ----------------
   默认桌面版；只有显式选择 portrait 才由 static/portrait.js 挂载全屏 UI。
   偏好存在 localStorage（douyin_ui_mode），刷新/换标签保持；纯前端，不碰账号数据。 */
function uiModePortraitOn() {
  try { return localStorage.getItem('douyin_ui_mode') === 'portrait'; } catch (error) { return false; }
}

function uiModeSwitchHtml() {
  const portrait = uiModePortraitOn();
  return `<section style="${panelStyle()}" id="uiModeSection">
    <h2 style="font-size:15px;margin:0 0 10px">界面模式</h2>
    <p style="color:var(--muted);font-size:12px;margin:0 0 8px">像抖音 App 一样全屏上下滑：一屏一个视频，右侧点赞 / 评论 / 收藏 / 分享，双击红心点赞，点评论弹出底部抽屉。</p>
    <label style="display:flex;align-items:center;justify-content:space-between;padding:8px 0;cursor:pointer">
      <span>竖屏模式（手机版）<small style="display:block;color:#999;font-size:12px">切换后立即生效，可随时切回桌面版</small></span>
      <input type="checkbox" id="uiModePortrait" role="switch" aria-label="竖屏模式（手机版）"
        style="width:20px;height:20px;flex:none;accent-color:var(--accent)" ${portrait ? 'checked' : ''}>
    </label>
    <p class="hint">默认关闭，桌面版保持原有左右布局；选择只保存在本机浏览器，不改动服务端数据。</p>
  </section>`;
}

async function settingsPage() {
  // H86：界面偏好不依赖登录，游客也能切换竖屏/桌面版。
  const uiModeSection = uiModeSwitchHtml();
  if (!AUTH.token) {
    return `<div class="page-head"><h1>设置</h1><p class="page-sub">界面与账号设置</p></div>
      ${uiModeSection}
      ${loginPrompt('登录后管理账号设置')}`;
  }
  let privacy = { likes_visible: true, default_visibility: 'public' };
  try {
    const data = await api('/api/users/me/privacy');
    privacy = data.privacy || privacy;
  } catch (error) {
    /* 未登录/旧 token 时保持默认值，页面其余功能仍可用 */
  }
  let teen = { enabled: false };
  try {
    teen = await api('/api/users/me/teen-mode', { allow401: true });
  } catch (error) {
    teen = state.teenMode || { enabled: false };
  }
  state.teenMode = teen;
  let isAdmin = false;
  try {
    const who = await api('/api/admin/whoami');
    isAdmin = Boolean(who.is_admin);
  } catch (error) {
    isAdmin = false;
  }
  const visOptions = ['public', 'followers', 'private'].map((value) =>
    `<option value="${value}" ${privacy.default_visibility === value ? 'selected' : ''}>${VISIBILITY_LABEL[value]}</option>`).join('');
  const theme = currentTheme();
  return `<div class="page-head"><h1>设置</h1><p class="page-sub">账号安全、隐私与运营入口</p></div>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 10px">外观</h2>
      <p style="color:var(--muted);font-size:12px;margin:0 0 8px">日间模式适合白天/户外；选择会记在本机。</p>
      <div class="theme-switch">
        <button class="theme-btn${theme === 'dark' ? ' active' : ''}" type="button" data-action="theme" data-theme="dark">🌙 夜间</button>
        <button class="theme-btn${theme === 'light' ? ' active' : ''}" type="button" data-action="theme" data-theme="light">☀️ 日间</button>
      </div>
    </section>
    ${uiModeSection}
    <section style="${panelStyle()}" id="teenSection">
      <h2 style="font-size:15px;margin:0 0 10px">青少年模式</h2>
      <label style="display:flex;align-items:center;justify-content:space-between;padding:8px 0;cursor:pointer">
        <span>开启青少年模式<small style="display:block;color:#999;font-size:12px">开启后首页 / 视频详情页顶部显示提示条</small></span>
        <input type="checkbox" id="teenEnabled" role="switch" ${teen.enabled ? 'checked' : ''}>
      </label>
      <p class="hint">本演示只保存开关状态并显示提示条，不按每日时长限制播放（真实时长拦截未实现）；服务端已记录 daily_limit_minutes 字段，当前不参与播放控制。</p>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 10px">观看</h2>
      <div class="form-actions">
        <a class="ghost-btn" href="#/history" style="text-decoration:none">观看历史</a>
        <a class="ghost-btn" href="#/history?tab=later" style="text-decoration:none">稍后再看</a>
      </div>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 10px">隐私</h2>
      <label style="display:flex;align-items:center;justify-content:space-between;padding:8px 0">
        <span>喜欢列表公开<small style="display:block;color:#999;font-size:12px">关闭后仅自己可见（7.3）</small></span>
        <input type="checkbox" id="likesVisible" ${privacy.likes_visible ? 'checked' : ''}>
      </label>
      <label style="display:flex;align-items:center;justify-content:space-between;padding:8px 0">
        <span>新作品默认可见性<small style="display:block;color:#999;font-size:12px">公开 / 仅粉丝 / 私密（7.5）</small></span>
        <select id="defaultVisibility">${visOptions}</select>
      </label>
      <div class="form-actions"><button class="primary-btn" type="button" data-action="save-privacy">保存隐私设置</button></div>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 10px">修改密码</h2>
      <p style="color:#999;font-size:12px;margin:0 0 8px">修改成功后所有设备上的旧登录态立即失效，需要重新登录（1.4）。</p>
      <form id="passwordForm" class="edit-form">
        <label>旧密码 <input type="password" id="oldPassword" autocomplete="current-password" required></label>
        <label>新密码 <input type="password" id="newPassword" autocomplete="new-password" minlength="6" required></label>
        <label>确认新密码 <input type="password" id="confirmPassword" autocomplete="new-password" minlength="6" required></label>
        <div class="form-actions"><button class="primary-btn" type="submit">修改密码</button></div>
      </form>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 10px">账号安全</h2>
      <div class="form-actions">
        <button class="ghost-btn" type="button" data-action="logout-all">退出所有设备</button>
        <button class="ghost-btn" type="button" data-action="logout">退出当前登录</button>
      </div>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 10px">注销账号</h2>
      <p style="color:#999;font-size:12px;margin:0 0 8px">注销后立即退出登录并拒绝再次登录；30 天冷静期内数据保留（软删除），可联系管理员恢复（1.5）。</p>
      <label style="display:block">输入密码确认
        <input type="password" id="deletePassword" autocomplete="current-password" placeholder="账号密码"></label>
      <div class="form-actions"><button class="ghost-btn danger-btn" type="button" data-action="delete-account">注销账号</button></div>
    </section>
    ${isAdmin ? `<section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 10px">运营</h2>
      <a class="primary-btn" href="#/admin" style="display:inline-block;text-decoration:none">进入管理后台</a>
    </section>` : ''}`;
}

async function relationsPage(route) {
  const id = Number(route.id) || meId();
  const type = route.query.get('type') === 'following' ? 'following' : 'followers';
  const isMe = Boolean(AUTH.user) && id === meId();
  let data = { items: [] };
  try {
    data = await api(`/api/users/${id}/${type}?limit=100`);
  } catch (error) {
    return errorView(error);
  }
  const users = data.items || [];
  const rows = users.map((item) => `<div style="display:flex;align-items:center;justify-content:space-between;padding:10px 0;border-bottom:1px solid #f0f0f0">
      <a href="#/profile/${item.id}" style="display:flex;align-items:center;gap:10px;text-decoration:none;color:inherit">
        ${avatar(item.nickname, asset(item.avatar))}
        <span><b>${esc(item.nickname)}</b><br><small style="color:#999">@${esc(item.username)}</small></span>
      </a>
      ${isMe && type === 'followers' ? `<button class="ghost-btn" type="button" data-action="remove-follower" data-id="${item.id}">移除粉丝</button>` : ''}
    </div>`).join('');
  return `<div class="page-head"><h1>${type === 'followers' ? '粉丝' : '关注'}</h1>
      <p class="page-sub">共 ${users.length} 人</p></div>
    ${rows || emptyView('人', type === 'followers' ? '还没有粉丝' : '还没有关注', '去 Feed 关注感兴趣的作者吧。', '')}`;
}

async function adminPage(route) {
  if (!AUTH.token) return loginPrompt('管理后台');
  // BUG-6：普通用户即使手输 #/admin 也不渲染后台，后端 /api/admin/* 同时返回 403。
  try {
    const who = await api('/api/admin/whoami');
    state.isAdmin = Boolean(who.is_admin);
  } catch {
    state.isAdmin = false;
  }
  if (!state.isAdmin) {
    return emptyView('权', '无权限', '当前账号没有管理员权限，请联系站点管理员。', '');
  }
  const offset = Number(route.query.get('offset') || 0);
  let stats = null;
  let users = { items: [], total: 0 };
  let videos = { items: [], total: 0 };
  let audit = { items: [], total: 0 };
  try {
    [stats, users, videos, audit] = await Promise.all([
      api('/api/admin/stats'),
      api(`/api/admin/users?limit=20&offset=${offset}`),
      api(`/api/admin/videos?limit=20&offset=${offset}`),
      api('/api/admin/audit?limit=20'),
    ]);
  } catch (error) {
    if (error.status === 403) {
      return emptyView('权', '需要管理员权限', '当前账号没有管理员权限，请使用管理员账号登录。', '');
    }
    return errorView(error);
  }
  const card = (label, value, hint = '') => `<div style="${panelStyle()};flex:1;min-width:110px;margin:4px">
      <div style="font-size:20px;font-weight:700">${value}</div>
      <div style="color:#666;font-size:12px">${label}</div>
      ${hint ? `<div style="color:#aaa;font-size:11px">${hint}</div>` : ''}
    </div>`;
  const cards = `<div style="display:flex;flex-wrap:wrap">
      ${card('DAU', stats.dau)}
      ${card('视频播放', fmtCount(stats.plays), '埋点 play ' + fmtCount(stats.play_events))}
      ${card('互动率', (stats.interaction_rate * 100).toFixed(2) + '%', '互动 ' + fmtCount(stats.interactions))}
      ${card('次日留存', (stats.retention_d1 * 100).toFixed(1) + '%')}
      ${card('用户', stats.users.total, '封禁 ' + stats.users.banned + ' / 注销 ' + stats.users.deleted)}
      ${card('视频', stats.videos.total, '下架 ' + stats.videos.taken_down)}
      ${card('埋点总数', fmtCount(stats.events_total))}
      ${card('今日新增用户', stats.new_users_today)}
    </div>`;
  const daily = (stats.daily || []).map((item) =>
    `<tr><td>${esc(item.date)}</td><td>${item.dau}</td><td>${item.plays}</td><td>${item.interactions}</td></tr>`).join('');
  const userRows = users.items.map((item) => `<tr>
      <td>${item.id}</td>
      <td>${esc(item.nickname)}<br><small style="color:#999">@${esc(item.username)}</small></td>
      <td>${item.video_count}</td><td>${item.follower_count}</td>
      <td style="color:${item.status === 'active' ? '#0a7' : item.status === 'banned' ? '#d00' : '#999'}">${esc(item.status)}</td>
      <td>${item.status === 'active'
        ? `<button class="ghost-btn" type="button" data-action="admin-ban" data-id="${item.id}">封禁</button>`
        : item.status === 'banned'
          ? `<button class="ghost-btn" type="button" data-action="admin-unban" data-id="${item.id}">解封</button>`
          : '—'}</td>
    </tr>`).join('');
  const videoRows = videos.items.map((item) => `<tr>
      <td>${item.id}</td><td>${esc(item.title)}</td><td>${esc(item.author)}</td>
      <td>${fmtCount(item.play_count)}</td>
      <td>${item.taken_down ? '<span style="color:#d00">已下架</span>' : esc(VISIBILITY_LABEL[item.visibility] || item.visibility)}</td>
      <td>${item.taken_down
        ? `<button class="ghost-btn" type="button" data-action="admin-restore" data-id="${item.id}">恢复</button>`
        : `<button class="ghost-btn" type="button" data-action="admin-takedown" data-id="${item.id}">下架</button>`}</td>
    </tr>`).join('');
  const auditRows = audit.items.map((item) => `<tr>
      <td>${esc(fmtDateTime(item.created_at))}</td>
      <td>${esc(item.actor || ('#' + item.actor_id))}</td>
      <td>${esc(item.action)}</td>
      <td>${esc(item.target_type)}#${item.target_id}</td>
      <td>${esc(item.detail || '—')}</td>
    </tr>`).join('');
  const tableStyle = 'width:100%;border-collapse:collapse;font-size:12px;background:var(--card);color:var(--text)';
  const th = 'text-align:left;padding:6px;border-bottom:1px solid var(--line);color:var(--muted);font-weight:600';
  const td = 'padding:6px;border-bottom:1px solid var(--line);vertical-align:top';
  return `<div class="page-head"><h1>管理后台</h1><p class="page-sub">用户 / 内容 / 统计 / 审计</p></div>
    ${cards}
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 8px">用户管理（${users.total}）</h2>
      <table style="${tableStyle}"><thead><tr><th style="${th}">ID</th><th style="${th}">用户</th><th style="${th}">作品</th><th style="${th}">粉丝</th><th style="${th}">状态</th><th style="${th}">操作</th></tr></thead>
        <tbody>${userRows}</tbody></table>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 8px">内容管理（${videos.total}）</h2>
      <table style="${tableStyle}"><thead><tr><th style="${th}">ID</th><th style="${th}">标题</th><th style="${th}">作者</th><th style="${th}">播放</th><th style="${th}">状态</th><th style="${th}">操作</th></tr></thead>
        <tbody>${videoRows}</tbody></table>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 8px">近 7 天统计</h2>
      <table style="${tableStyle}"><thead><tr><th style="${th}">日期</th><th style="${th}">DAU</th><th style="${th}">播放埋点</th><th style="${th}">互动</th></tr></thead>
        <tbody>${daily || '<tr><td colspan="4" style="padding:8px;color:#999">暂无数据</td></tr>'}</tbody></table>
    </section>
    <section style="${panelStyle()}">
      <h2 style="font-size:15px;margin:0 0 8px">审计日志（${audit.total}）</h2>
      <table style="${tableStyle}"><thead><tr><th style="${th}">时间</th><th style="${th}">操作人</th><th style="${th}">动作</th><th style="${th}">对象</th><th style="${th}">详情</th></tr></thead>
        <tbody>${auditRows || '<tr><td colspan="5" style="padding:8px;color:#999">暂无审计记录</td></tr>'}</tbody></table>
    </section>
    <div class="form-actions" style="justify-content:center">
      ${offset > 0 ? `<a class="ghost-btn" href="#/admin?offset=${Math.max(0, offset - 20)}">上一页</a>` : ''}
      <button class="ghost-btn" type="button" data-action="refresh">刷新</button>
      <a class="ghost-btn" href="#/admin?offset=${offset + 20}">下一页</a>
    </div>`;
}

/* ---------------- 设置页/后台的操作 ---------------- */

async function savePrivacy() {
  const likesVisible = $('#likesVisible') ? $('#likesVisible').checked : true;
  const defaultVisibility = $('#defaultVisibility') ? $('#defaultVisibility').value : 'public';
  try {
    await api('/api/users/me/privacy', {
      method: 'PUT',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ likes_visible: likesVisible, default_visibility: defaultVisibility }),
    });
    toast('隐私设置已保存', 'ok');
  } catch (error) {
    toast('保存失败：' + error.message, 'err');
  }
}

async function changePassword() {
  const oldPassword = $('#oldPassword')?.value || '';
  const newPassword = $('#newPassword')?.value || '';
  const confirmPassword = $('#confirmPassword')?.value || '';
  if (newPassword.length < 6) {
    toast('新密码至少 6 位', 'err');
    return;
  }
  if (newPassword !== confirmPassword) {
    toast('两次输入的新密码不一致', 'err');
    return;
  }
  try {
    await api('/api/auth/password', {
      method: 'PUT',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ old_password: oldPassword, new_password: newPassword }),
    });
    clearAuth();
    toast('密码已修改，请用新密码重新登录', 'ok');
    location.hash = '#/login';
  } catch (error) {
    toast('修改失败：' + error.message, 'err');
  }
}

async function logoutAll() {
  try {
    await api('/api/auth/logout-all', { method: 'POST' });
  } catch (error) {
    /* 即使已被吊销也继续清理本地登录态 */
  }
  clearAuth();
  toast('已退出所有设备', 'ok');
  location.hash = '#/login';
}

async function deleteAccount() {
  const password = $('#deletePassword')?.value || '';
  if (!password) {
    toast('请输入密码确认注销', 'err');
    return;
  }
  if (!window.confirm('确认注销账号？注销后 30 天内无法登录。')) return;
  try {
    await api('/api/auth/delete-account', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ password }),
    });
    clearAuth();
    toast('账号已注销（30 天冷静期）', 'ok');
    location.hash = '#/feed';
  } catch (error) {
    toast('注销失败：' + error.message, 'err');
  }
}

async function setVideoPin(id, pinned) {
  try {
    await api(`/api/videos/${id}/pin`, {
      method: 'PUT',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ pinned }),
    });
    toast(pinned ? '已置顶' : '已取消置顶', 'ok');
    await render();
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  }
}

async function removeFollower(id) {
  try {
    await api(`/api/users/me/followers/${id}`, { method: 'DELETE' });
    toast('已移除粉丝', 'ok');
    await render();
  } catch (error) {
    toast('移除失败：' + error.message, 'err');
  }
}

async function adminSetBan(id, banned) {
  try {
    await api(`/api/admin/users/${id}/ban`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ banned }),
    });
    toast(banned ? '已封禁' : '已解封', 'ok');
    await render();
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  }
}

async function adminSetTakenDown(id, down) {
  try {
    await api(`/api/admin/videos/${id}/take-down`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ taken_down: down }),
    });
    toast(down ? '已下架' : '已恢复', 'ok');
    await render();
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  }
}

async function saveProfile(form) {
  const nickname = $('#editNickname')?.value.trim();
  const avatar = $('#editAvatar')?.value.trim();
  const bio = $('#editBio')?.value.trim();
  try {
    const data = await api('/api/users/me', {
      method: 'PATCH',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ nickname, avatar, bio }),
    });
    AUTH.user = data.user;
    state.editingProfile = false;
    updateAuthEntry();
    toast('资料已更新', 'ok');
    await render();
  } catch (error) {
    toast('保存失败：' + error.message, 'err');
  }
}

/* ---------------- 功能扩展：播放器控制器 / 评论点赞 / 稍后再看 ---------------- */

// F2：会话级去重——同一视频只上报一次有效播放（刷新页面 = 新会话）。
const reportedPlays = new Set();

/* P3-3：按视频 id 更新统计节点。SPA 切页后旧节点已卸载，回写时必须重新查询，
   不能持有旧引用；带 data-video-id 的容器用来避免把别的视频的播放数写花。 */
function applyPlayCount(videoId, value) {
  const count = Math.max(0, Number(value) || 0);
  $$('[data-play-count]').forEach((node) => {
    const owner = node.closest('[data-video-id]');
    if (owner && Number(owner.dataset.videoId) !== Number(videoId)) return;
    node.dataset.raw = String(count);
    node.textContent = fmtCount(count);
  });
}

// F2：有效播放上报（>=3s 且 >=10%）；失败静默，绝不打扰用户。
function reportPlay(videoId) {
  const id = Number(videoId);
  if (!id || reportedPlays.has(id)) return;
  reportedPlays.add(id);
  const node = $('[data-play-count]');
  const before = node ? (Number(node.dataset.raw) || 0) : 0;
  // P3-3：先本地 +1，不等网络往返；响应回来用后端真值校正，失败则回滚，不制造假播放量。
  applyPlayCount(id, before + 1);
  api('/api/events', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({
      event: 'play',
      target: `video:${id}`,
      ts: Math.floor(Date.now() / 1000),
    }),
  }).then((data) => {
    // 接口回传累加后的真实值，用它覆盖乐观值（包含并发播放的累加）。
    if (data && Number(data.play_count) > 0) applyPlayCount(id, data.play_count);
  }).catch(() => { applyPlayCount(id, before); /* 上报失败回滚并静默：播放不受影响 */ });
}

/* P2-3：进入详情页即尝试播放（对齐「点开即播」）。浏览器 autoplay 策略会以
   NotAllowedError 拒绝，此时保留原生 controls 并显示「点击播放」入口，不静默。
   播放计数仍由 setupVideoController 的「>=3s 且 >=10%」门槛决定，进入不计数。 */
function tryAutoPlay(player) {
  const hint = $('#autoplayHint');
  const showHint = (label, detail) => {
    if (!hint || !hint.isConnected || !player.isConnected) return;
    hint.textContent = label;
    hint.title = detail || '';
    hint.hidden = false;
  };
  let pending;
  try {
    pending = player.play();
  } catch (error) {
    pending = Promise.reject(error);
  }
  Promise.resolve(pending).then(() => {
    if (hint && hint.isConnected && player.isConnected) hint.hidden = true;
  }).catch((error) => {
    if (!player.isConnected) return;
    if (player.error) {
      showHint('视频加载失败，点击重试', String(player.error.message || player.error.code || ''));
    } else {
      showHint('▶ 点击播放', String((error && error.name) || 'autoplay blocked'));
    }
  });
}

function setupVideoController(player, videoId) {
  const hint = $('#resumeHint');
  const local = loadLocalProgress(videoId);
  const fromServer = Number(player.dataset.resume) || 0;
  const target = Math.max(fromServer, local ? local.progress_ms : 0);
  const speed = savedSpeed();
  player.playbackRate = speed;

  player.addEventListener('loadedmetadata', () => {
    const durationMs = Math.round((player.duration || 0) * 1000);
    if (target > 1500 && durationMs > 0 && target < durationMs * 0.95) {
      player.currentTime = target / 1000;
      if (hint) {
        hint.hidden = false;
        hint.textContent = `已从 ${fmtDuration(target)} 继续播放`;
      }
    }
  });

  let lastSync = 0;
  const push = (force) => {
    // P2-3 配套：自动播放让游客也会触发 timeupdate；没有登录态就没有历史可同步，
    // 不再向 /api/history 发必然 401 的请求（控制台噪音 + 无谓网络）。
    if (!AUTH.token) return;
    const progressMs = Math.round((player.currentTime || 0) * 1000);
    const durationMs = Math.round((player.duration || 0) * 1000);
    saveLocalProgress(videoId, progressMs, durationMs);
    const now = Date.now();
    if (!force && now - lastSync < 5000) return;
    if (progressMs < 1000) return;
    lastSync = now;
    api('/api/history', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ video_id: videoId, progress_ms: progressMs, duration_ms: durationMs }),
    }).catch(() => { /* 历史同步失败不影响播放 */ });
  };
  // F2：3s 下限防止进入即计数；10%（或播到结尾）兜住长视频。
  let playReported = false;
  const maybeReportPlay = () => {
    if (playReported) return;
    const played = player.currentTime || 0;
    if (played < 3) return;
    const duration = player.duration || 0;
    if (duration > 0 && played / duration < 0.1 && played < duration - 0.5) return;
    playReported = true;
    reportPlay(videoId);
  };
  player.addEventListener('timeupdate', () => {
    push(false);
    maybeReportPlay();
  });
  player.addEventListener('pause', () => push(true));
  player.addEventListener('ended', () => push(true));
}

/* ---------------- H45 视频弹幕（最小可用） ----------------
   数据：GET /api/videos/:id/danmaku?after_id=N 增量拉取；POST 需登录。
   播放：timeupdate 每 ~250ms 触发，把 time_ms 落在 [now-600, now+120] 的条目
   上屏；seek 超过 1.5s 时把已过去的条目标记 launched，避免跳进度后补发一屏。
   避让：6 条轨道，选「最久未使用」的一条；同一秒多条自然错开。 */
const DANMAKU_LANES = 6;
// 轨道高度间隔：layer 高度的 14%，从 6% 起，避开播放器顶部返回按钮。
const DANMAKU_LANE_STEP = 14;

function danmakuOn() {
  return state.danmaku.enabled;
}

function paintDanmakuToggle() {
  const button = $('#danmakuToggle');
  const on = danmakuOn();
  if (button) {
    button.textContent = on ? '弹幕 开' : '弹幕 关';
    button.setAttribute('aria-pressed', on ? 'true' : 'false');
    button.classList.toggle('off', !on);
  }
  const layer = $('#danmakuLayer');
  if (layer) layer.hidden = !on;
}

function resetDanmakuState(videoId) {
  if (state.danmaku.timer) clearInterval(state.danmaku.timer);
  state.danmaku = {
    videoId,
    items: [],
    seen: new Set(),
    launched: new Set(),
    lastId: 0,
    timer: 0,
    enabled: localStorage.getItem('douyin_danmaku') !== 'off',
    sending: false,
    lanes: [],
    lastTickMs: 0,
  };
}

function appendDanmakuItems(items) {
  const fresh = [];
  (items || []).forEach((item) => {
    const id = Number(item && item.id) || 0;
    if (!id || state.danmaku.seen.has(id)) return;
    state.danmaku.seen.add(id);
    if (id > state.danmaku.lastId) state.danmaku.lastId = id;
    state.danmaku.items.push(item);
    fresh.push(item);
  });
  return fresh;
}

function fetchDanmaku(afterId) {
  const videoId = state.danmaku.videoId;
  if (!videoId) return Promise.resolve([]);
  return api(`/api/videos/${videoId}/danmaku?after_id=${afterId}&limit=200`)
    .then((data) => {
      // 慢响应可能落在切页之后：只把结果交给仍属于同一视频的弹幕状态。
      if (state.danmaku.videoId !== videoId) return [];
      return appendDanmakuItems(data && data.items);
    })
    .catch(() => []);
}

/* H49：弹幕里的 @昵称 高亮（只做视觉，不跳转——弹幕在飞，点击体验差）。
   昵称来源与评论 @ 一致：state.users（真实用户）；匹配不到用户时保持纯文本
   （与后端「找不到昵称忽略」一致）。最长昵称优先，避免 @小食 抢先命中
   @山野小食光。输出全部经过 esc()，弹幕内容不会被当成 HTML 执行。 */
function danmakuContentHtml(content) {
  const text = String(content || '');
  const users = state.users ? Array.from(state.users.values()) : [];
  const names = users
    .map((user) => ({ id: Number(user.id) || 0, name: String(user.nickname || '') }))
    .filter((user) => user.id > 0 && user.name)
    .sort((left, right) => right.name.length - left.name.length);
  let out = '';
  let index = 0;
  while (index < text.length) {
    if (text[index] === '@') {
      const hit = names.find((user) => text.startsWith(user.name, index + 1));
      if (hit) {
        out += `<span class="mention">@${esc(hit.name)}</span>`;
        index += 1 + hit.name.length;
        continue;
      }
    }
    const next = text.indexOf('@', index + 1);
    const end = next < 0 ? text.length : next;
    out += esc(text.slice(index, end));
    index = end;
  }
  return out;
}

/* 选轨道：优先用最久没被占用的那条；首次全部为空时从 0 开始。 */
function danmakuLane(now) {
  const lanes = state.danmaku.lanes;
  let lane = 0;
  for (let i = 0; i < DANMAKU_LANES; i += 1) {
    if (lanes[i] === undefined) {
      lanes[i] = now;
      return i;
    }
    if (lanes[i] < lanes[lane]) lane = i;
  }
  lanes[lane] = now;
  return lane;
}

/* 上屏一条：内容经 danmakuContentHtml() 逐段 esc() 后再拼 HTML（@昵称高亮
   只加 <span>，不引入用户 HTML）；6-9s 线性右→左，animationend 自删。 */
function spawnDanmaku(item) {
  const id = Number(item && item.id) || 0;
  if (!id || state.danmaku.launched.has(id)) return false;
  const layer = $('#danmakuLayer');
  if (!layer || !danmakuOn()) return false;
  state.danmaku.launched.add(id);
  const lane = danmakuLane(Date.now());
  const node = document.createElement('div');
  node.className = 'danmaku-item';
  node.dataset.id = String(id);
  node.innerHTML = danmakuContentHtml(item.content);
  const color = String(item.color || '');
  if (/^#[0-9a-fA-F]{6}$/.test(color)) node.style.color = color;
  node.style.top = `${6 + lane * DANMAKU_LANE_STEP}%`;
  const textLength = node.textContent.length;
  node.style.animationDuration = `${Math.min(9, Math.max(6, 6 + textLength * 0.08))}s`;
  node.addEventListener('animationend', () => node.remove());
  // 先暂停，量完宽度写入 --danmaku-distance 再启动，避免动画按默认距离跑一帧。
  node.style.animationPlayState = 'paused';
  layer.appendChild(node);
  const distance = Math.max(320, (layer.clientWidth || 640) + node.offsetWidth);
  node.style.setProperty('--danmaku-distance', `${distance}px`);
  node.style.animationPlayState = 'running';
  return true;
}

/* 播放推进：按 currentTime 匹配 time_ms；seek 后跳过已过去的条目。 */
function tickDanmaku() {
  const player = $('#player');
  if (!player || !danmakuOn()) return;
  const now = Math.round((player.currentTime || 0) * 1000);
  const last = state.danmaku.lastTickMs;
  if (last && Math.abs(now - last) > 1500) {
    state.danmaku.items.forEach((item) => {
      if (Number(item.time_ms) < now - 300) {
        state.danmaku.launched.add(Number(item.id));
      }
    });
  }
  state.danmaku.lastTickMs = now;
  const due = state.danmaku.items.filter((item) => {
    const time = Number(item.time_ms) || 0;
    const id = Number(item.id) || 0;
    return id && !state.danmaku.launched.has(id)
      && time <= now + 120 && time >= now - 600;
  });
  due.forEach(spawnDanmaku);
}

function startDanmakuPolling(id) {
  stopDanmakuPolling();
  if (!state.danmaku.enabled) return;
  state.danmaku.timer = window.setInterval(() => {
    if (document.visibilityState !== 'visible') return;
    if (!state.route || state.route.name !== 'video') return;
    if (!state.danmaku.enabled || Number(state.route.id) !== Number(id)) return;
    fetchDanmaku(state.danmaku.lastId);
  }, 2000);
}

function stopDanmakuPolling() {
  if (state.danmaku.timer) {
    clearInterval(state.danmaku.timer);
    state.danmaku.timer = 0;
  }
}

function toggleDanmaku() {
  state.danmaku.enabled = !state.danmaku.enabled;
  localStorage.setItem('douyin_danmaku', state.danmaku.enabled ? 'on' : 'off');
  paintDanmakuToggle();
  const layer = $('#danmakuLayer');
  if (layer) layer.innerHTML = '';
  state.danmaku.launched.clear();
  state.danmaku.lastTickMs = 0;
  if (state.danmaku.enabled) {
    startDanmakuPolling(state.danmaku.videoId);
    tickDanmaku();
    toast('弹幕已开启', 'ok');
  } else {
    stopDanmakuPolling();
    toast('弹幕已关闭', 'ok');
  }
}

/* 发送：未登录先引导登录；time_ms 取当前播放位置，成功后本地即时上屏。 */
function sendDanmaku(form) {
  const input = $('#danmakuInput');
  const content = input ? input.value.trim() : '';
  if (!content || state.danmaku.sending) return;
  if (!AUTH.token) {
    toast('请先登录');
    location.hash = loginRedirectHash();
    return;
  }
  if (!state.danmaku.videoId) return;
  state.danmaku.sending = true;
  const player = $('#player');
  const timeMs = Math.max(0, Math.round((player ? player.currentTime : 0) * 1000));
  api(`/api/videos/${state.danmaku.videoId}/danmaku`, {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ content, time_ms: timeMs, color: '#ffffff' }),
  }).then((data) => {
    if (input && input.isConnected) input.value = '';
    const item = data && data.item;
    if (!item) return;
    appendDanmakuItems([item]);
    // 本地即时显示：不等下一次 timeupdate；time_ms 仍是真实播放位置，回放不受影响。
    spawnDanmaku(item);
    toast('弹幕已发送', 'ok');
  }).catch((error) => {
    toast('发送失败：' + error.message, 'err');
  }).finally(() => {
    state.danmaku.sending = false;
  });
}

function setupDanmaku(player, videoId) {
  resetDanmakuState(Number(videoId) || 0);
  paintDanmakuToggle();
  if (!player || !state.danmaku.videoId) return;
  player.addEventListener('timeupdate', tickDanmaku);
  player.addEventListener('seeking', () => {
    state.danmaku.lastTickMs = 0;
  });
  player.addEventListener('play', () => startDanmakuPolling(state.danmaku.videoId));
  player.addEventListener('pause', stopDanmakuPolling);
  player.addEventListener('ended', stopDanmakuPolling);
  if (!player.paused) startDanmakuPolling(state.danmaku.videoId);
  fetchDanmaku(0).then(() => tickDanmaku());
  const form = $('#danmakuForm');
  if (form) {
    form.addEventListener('submit', (event) => {
      event.preventDefault();
      sendDanmaku(form);
    });
  }
  const input = $('#danmakuInput');
  if (input) {
    input.addEventListener('keydown', (event) => {
      if (event.key !== 'Enter') return;
      if (event.isComposing || event.keyCode === 229) return;
      if (event.shiftKey || event.altKey || event.ctrlKey || event.metaKey) return;
      event.preventDefault();
      sendDanmaku(form);
    });
  }
}

async function likeComment(button) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  const id = Number(button.dataset.id) || 0;
  if (!id) return;
  const liked = button.dataset.liked === 'true';
  button.disabled = true;
  try {
    const data = await api(`/api/comments/${id}/like`, { method: liked ? 'DELETE' : 'POST' });
    const now = !liked;
    button.dataset.liked = String(now);
    button.classList.toggle('liked', now);
    const counter = button.querySelector('span');
    if (counter && typeof data.like_count === 'number') counter.textContent = fmtCount(data.like_count);
    toast(now ? '已点赞评论' : '已取消点赞', 'ok');
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  } finally {
    button.disabled = false;
  }
}

async function toggleWatchLater(button) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  const id = Number(button.dataset.id) || 0;
  const saved = button.dataset.saved === 'true';
  button.disabled = true;
  try {
    await api(`/api/videos/${id}/watch-later`, { method: saved ? 'DELETE' : 'POST' });
    const now = !saved;
    button.dataset.saved = String(now);
    button.classList.toggle('liked', now);
    button.textContent = now ? '✓ 已加稍后再看' : '＋ 稍后再看';
    toast(now ? '已加入稍后再看' : '已移出稍后再看', 'ok');
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  } finally {
    button.disabled = false;
  }
}

/* ---------------- 观看历史 / 稍后再看 ---------------- */

function historyCard(item, tab) {
  const duration = Number(item.duration_ms) || 0;
  const progress = Number(item.progress_ms) || 0;
  const percent = duration > 0 ? Math.min(100, Math.round(progress / duration * 100)) : 0;
  return `<article class="history-item">
    <a class="history-cover" href="#/video/${item.id}" aria-label="${esc(item.title)}">
      <img src="${esc(asset(item.cover))}" alt="" loading="lazy" onerror="this.style.opacity=0">
      <span class="duration">${fmtDuration(duration)}</span>
      ${tab === 'recent' ? `<span class="progress"><i style="width:${percent}%"></i></span>` : ''}
    </a>
    <div class="history-body">
      <h3><a href="#/video/${item.id}">${esc(item.title)}</a></h3>
      <p class="meta">${esc(item.author)} · ${tab === 'recent' ? `看到 ${fmtDuration(progress)}` : '待看'}</p>
      <div class="history-actions">
        <a class="ghost-btn" href="#/video/${item.id}">${tab === 'recent' ? '继续观看' : '去观看'}</a>
        <button class="link-btn" type="button" data-action="${tab === 'later' ? 'watch-later-remove' : 'history-remove'}"
          data-id="${item.id}">移除</button>
      </div>
    </div>
  </article>`;
}

async function historyPage(route) {
  if (!AUTH.token) return loginPrompt('观看历史');
  const tab = route.query.get('tab') === 'later' ? 'later' : 'recent';
  const data = tab === 'later'
    ? await api('/api/watch-later?limit=50')
    : await api('/api/history?limit=50');
  const items = data.items || [];
  const head = pageHead('观看历史',
    tab === 'later' ? '稍后再看 · 独立于收藏夹' : '最近看过 · 自动记录进度');
  const tabs = `<div class="history-bar">
    <div class="seg" role="tablist">
      <button class="${tab === 'recent' ? 'active' : ''}" type="button" data-action="history-tab" data-tab="recent">观看历史</button>
      <button class="${tab === 'later' ? 'active' : ''}" type="button" data-action="history-tab" data-tab="later">稍后再看</button>
    </div>
    ${tab === 'recent' && items.length
      ? '<button class="ghost-btn" type="button" data-action="history-clear">清空历史</button>' : ''}
  </div>`;
  const body = items.length
    ? `<div class="history-list">${items.map((item) => historyCard(item, tab)).join('')}</div>`
    : emptyView(tab === 'later' ? '待' : '史',
        tab === 'later' ? '还没有稍后再看的视频' : '还没有观看记录',
        tab === 'later' ? '在视频详情页点「稍后再看」，通勤时存起来晚上看。' : '去首页刷几个视频，进度会自动记录。',
        '<a class="primary-btn" href="#/feed">去首页</a>');
  return `${head}${tabs}${body}`;
}

/* ---------------- 话题页 ---------------- */

async function topicPage(route) {
  const topic = String(route.topic || '').trim();
  if (!topic) return errorView(new ApiError(400, '话题名不能为空'));
  const data = await api(`/api/topics/${encodeURIComponent(topic)}`);
  const items = data.items || [];
  const head = pageHead(`#${topic}`,
    `${fmtCount(data.video_count)} 个视频 · ${fmtCount(data.play_count)} 次播放`);
  const body = items.length
    ? `<div class="feed-list">${items.map(feedCard).join('')}</div>`
    : emptyView('话', '这个话题还没有视频', '成为第一个发布者吧。', '');
  return head + body;
}

async function removeHistoryItem(id, tab) {
  try {
    if (tab === 'later') await api(`/api/videos/${id}/watch-later`, { method: 'DELETE' });
    else await api(`/api/history/${id}`, { method: 'DELETE' });
    toast(tab === 'later' ? '已移出稍后再看' : '已从历史移除', 'ok');
    await render();
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  }
}

async function clearHistory() {
  if (!window.confirm('清空全部观看历史？')) return;
  try {
    await api('/api/history', { method: 'DELETE' });
    toast('观看历史已清空', 'ok');
    await render();
  } catch (error) {
    toast('清空失败：' + error.message, 'err');
  }
}

/* ---------------- 搜索 ---------------- */

function resultCard(video) {
  const tags = (video.tags || []).slice(0, 3)
    .map((tag) => `<span class="tag">#${esc(tag)}</span>`).join('');
  return `<a class="result-card" href="#/video/${video.id}">
    <span class="thumb"><img src="${esc(asset(video.cover))}" alt="" loading="lazy" onerror="this.style.opacity=0">
      <span class="duration">${fmtDuration(video.duration_ms)}</span></span>
    <span class="result-body">
      <h3>${esc(video.title)}</h3>
      <span class="meta">${esc(video.author)} · ♥ ${fmtCount(video.like_count)}</span>
      <span class="tags">${tags}</span>
    </span>
  </a>`;
}

function userResultCard(user, following, followers) {
  const uid = Number(user.id) || 0;
  const isMine = uid === meId();
  // P3-1：搜索结果卡内联关注按钮（未登录/自己 不显示），按钮与主页链接并排，点击不误跳主页。
  const followButton = AUTH.token && !isMine
    ? `<button class="ghost-btn follow-inline" type="button" data-action="follow" data-id="${uid}"
        data-following="${following ? 'true' : 'false'}">${following ? '已关注' : '关注'}</button>`
    : '';
  const fans = Number.isFinite(followers)
    ? `<span class="meta" data-follower-count data-raw="${followers}">${fmtCount(followers)} 粉丝</span>`
    : '';
  return `<div class="result-card">
    <a class="result-main" href="#/profile/${uid}">
      ${avatar(user.nickname, asset(user.avatar))}
      <span class="result-body">
        <h3>${esc(user.nickname)}</h3>
        <span class="meta">@${esc(user.username)} · ${esc(user.bio || '这个人很神秘，什么都没写')}</span>
        ${fans}
      </span>
    </a>
    ${followButton}
  </div>`;
}

/// P3-1：一次拉「我关注的人」判定结果卡初态；粉丝数按用户取 stats（Map 缓存，重复搜索不重复请求）。
async function userResultsHtml(items) {
  const following = new Set();
  if (AUTH.token && meId() > 0) {
    try {
      const data = await api(`/api/users/${meId()}/following?limit=100`);
      (data.items || []).forEach((user) => following.add(Number(user.id)));
    } catch {
      /* 关注列表失败时按「未关注」渲染，点击仍以后端幂等结果为准 */
    }
  }
  const stats = new Map();
  await Promise.all(items.map(async (user) => {
    const id = Number(user.id) || 0;
    if (!id) return;
    if (state.userStats && state.userStats.has(id)) {
      stats.set(id, state.userStats.get(id));
      return;
    }
    try {
      const data = await api(`/api/users/${id}/stats`);
      const followers = Number(data.followers) || 0;
      stats.set(id, followers);
      state.userStats = state.userStats || new Map();
      state.userStats.set(id, followers);
    } catch {
      stats.set(id, NaN);
    }
  }));
  return `<div class="search-results">${items.map((user) =>
    userResultCard(user, following.has(Number(user.id)), stats.get(Number(user.id)))).join('')}</div>`;
}

function tagResultChips(items) {
  const chips = items.map((tag) => `<a class="chip" href="#/topic/${encodeURIComponent(tag.name)}">
      #${esc(tag.name)}<b>${fmtCount(tag.video_count)}视频 · ${fmtCount(tag.play_count)}播放</b></a>`).join('');
  return `<div class="tag-cloud" style="padding-top:8px">${chips}</div>`;
}

function suggestionChips(items) {
  if (!items || !items.length) return '';
  return `<div class="tag-cloud">${items.map((item) => {
    const prefix = item.type === 'tag' ? '#' : item.type === 'user' ? '@' : '▶ ';
    return `<button class="chip" type="button" data-action="search-suggest" data-q="${esc(item.text)}">${prefix}${esc(item.text)}</button>`;
  }).join('')}</div>`;
}

function hotListHtml(hot) {
  const items = (hot && hot.items) || [];
  if (!items.length) {
    return '<p class="hint" style="padding:0 16px">暂无热搜数据</p>';
  }
  return `<h2 class="section-title">热搜榜</h2>
    <div class="tag-cloud">${items.map((tag) => `<button class="chip" type="button" data-action="search-tag" data-tag="${esc(tag.name)}">
      <b>${tag.rank}</b> #${esc(tag.name)}<b>${fmtCount(tag.play_count)}</b></button>`).join('')}</div>`;
}

function searchTypeTabs(type) {
  const options = [['video', '视频'], ['user', '用户'], ['tag', '标签']];
  return `<div class="seg" id="searchTypeSeg">${options.map(([key, label]) =>
    `<button class="${type === key ? 'active' : ''}" type="button" data-action="search-type" data-type="${key}">${label}</button>`).join('')}</div>`;
}

function searchSortTabs(sort) {
  const options = [['hot', '最热'], ['time', '最新'], ['duration', '时长']];
  return `<div class="seg" id="searchSortSeg">${options.map(([key, label]) =>
    `<button class="${sort === key ? 'active' : ''}" type="button" data-action="search-sort" data-sort="${key}">${label}</button>`).join('')}</div>`;
}

async function searchResultsHtml(query, type, data) {
  const items = (data && data.items) || [];
  const suggestions = (data && data.suggestions) || [];
  if (!items.length) {
    let fallback = '';
    const popular = await api('/api/search?type=video&sort=hot&limit=6&browse=1').catch(() => null);
    if (popular && (popular.items || []).length) {
      fallback = `<h2 class="section-title">热门推荐</h2>
        <div class="search-results">${popular.items.map(resultCard).join('')}</div>`;
    }
    const what = type === 'user' ? '用户' : type === 'tag' ? '标签' : '视频';
    return `${suggestionChips(suggestions)}
      ${emptyView('搜', '没有找到相关结果', `没有匹配 “${esc(query)}” 的${what}，换个关键词试试。`,
        '<button class="primary-btn" type="button" data-action="search-clear">清空搜索</button>')}
      ${fallback}`;
  }
  const results = type === 'user'
    ? await userResultsHtml(items)
    : type === 'tag'
      ? tagResultChips(items)
      : `<div class="search-results">${items.map(resultCard).join('')}</div>`;
  const more = data && data.total > items.length ? ` · 共 ${data.total} 条` : '';
  return `<div class="page-head" style="padding-top:8px"><div><h1 style="font-size:16px">搜索结果</h1>
      <p>“${esc(query)}” · ${items.length} 条${more}</p></div></div>
    ${results}`;
}

async function searchDefaultBody() {
  const [hot, tags, popular] = await Promise.all([
    api('/api/search/hot?limit=10').catch(() => null),
    ensureTags().catch(() => []),
    api('/api/search?type=video&sort=hot&limit=6&browse=1').catch(() => null),
  ]);
  const videos = (popular && popular.items) || [];
  const hotTags = (hot && hot.items) || [];
  const chipTags = hotTags.length ? hotTags : (tags || []).slice(0, 16);
  const chips = chipTags.map((tag) => `<button class="chip" type="button" data-action="search-tag" data-tag="${esc(tag.name)}">
      #${esc(tag.name)}<b>${tag.play_count ? fmtCount(tag.play_count) + '播放' : tag.video_count}</b></button>`).join('');
  return `${hotListHtml(hot)}
    <h2 class="section-title">热门标签</h2>
    <div class="tag-cloud">${chips || '<span class="hint">标签库为空</span>'}</div>
    <h2 class="section-title">随便看看</h2>
    <div class="search-results">${videos.map(resultCard).join('') || '<p class="hint" style="padding:0 16px">暂无推荐视频</p>'}</div>`;
}

async function loadSuggestions(query) {
  const box = $('#searchSuggest');
  if (!box) return;
  const q = String(query || '').trim();
  if (Array.from(q.replace(/^#/, '')).length < 2) {
    box.innerHTML = '';
    return;
  }
  try {
    const data = await api('/api/search/suggest?q=' + encodeURIComponent(q));
    box.innerHTML = suggestionChips((data && data.items) || []);
  } catch {
    box.innerHTML = '';
  }
}

async function runSearch(query, updateHash = true) {
  const q = String(query || '').trim();
  const input = $('#searchInput');
  if (input && input.value !== q) input.value = q;
  const bodyElement = $('#searchBody');
  if (!bodyElement) return;
  history.replaceState(null, '', `#/search${q ? `?q=${encodeURIComponent(q)}` : ''}`);
  const suggestBox = $('#searchSuggest');
  if (suggestBox) suggestBox.innerHTML = '';
  if (!q) {
    bodyElement.innerHTML = await searchDefaultBody();
    return;
  }
  bodyElement.innerHTML = '<p class="hint" style="padding:0 16px">搜索中…</p>';
  try {
    const type = state.searchType || 'video';
    const params = new URLSearchParams({ q, type, limit: '30' });
    if (type === 'video') params.set('sort', state.searchSort || 'hot');
    const data = await api('/api/search?' + params.toString());
    bodyElement.innerHTML = await searchResultsHtml(q, type, data);
  } catch (error) {
    bodyElement.innerHTML = errorView(error);
  }
}

async function searchPage(route) {
  const query = (route.query.get('q') || '').trim();
  const type = ['video', 'user', 'tag'].includes(state.searchType) ? state.searchType : 'video';
  const sort = ['hot', 'time', 'duration'].includes(state.searchSort) ? state.searchSort : 'hot';
  let body;
  if (query) {
    const params = new URLSearchParams({ q: query, type, limit: '30' });
    if (type === 'video') params.set('sort', sort);
    const data = await api('/api/search?' + params.toString()).catch((error) => ({ error }));
    body = data && data.error
      ? errorView(data.error)
      : await searchResultsHtml(query, type, data);
  } else {
    body = await searchDefaultBody();
  }
  await ensureUsers().catch(() => null);
  return `<div class="search-bar">
      <input id="searchInput" type="search" value="${esc(query)}" placeholder="搜索视频 / 作者 / 标签" autocomplete="off" enterkeyhint="search">
      <button type="button" data-action="search-submit">搜索</button>
    </div>
    <div id="searchSuggest"></div>
    ${searchTypeTabs(type)}
    ${type === 'video' ? searchSortTabs(sort) : ''}
    <div id="searchBody">${body}</div>`;
}

/* ---------------- 消息 ---------------- */

const NOTIFY_META = {
  like: { icon: '♥', label: '赞' },
  comment: { icon: '评', label: '评论' },
  reply: { icon: '回', label: '回复' },
  follow: { icon: '关', label: '关注' },
  system: { icon: '系', label: '系统' },
  review: { icon: '审', label: '审核' },
  // H47：评论里 @我 的通知
  mention: { icon: '@', label: '提及' },
  // P2-1：审核通知在上游/历史数据里也可能叫 audit/approve，展示与跳转按同一类处理。
  audit: { icon: '审', label: '审核' },
  approve: { icon: '审', label: '审核' },
};

function notificationItemsHtml(items) {
  if (!items.length) {
    return emptyView('信', '暂无通知', '有人点赞、评论或关注你时，会出现在这里。', '');
  }
  return `<div class="notif-list">${items.map((item) => {
    const meta = NOTIFY_META[item.type] || { icon: '•', label: item.type };
    const content = item.content || meta.label;
    const actor = item.actor && !String(content).startsWith(item.actor) ? item.actor + ' ' : '';
    // P2-1：把跳转目标写进 DOM。4s 轮询重渲染期间 state 可能已换新，点击仍按当前节点跳转，
    // 不再依赖「点击瞬间 state.notifications 里还 find 得到同一条」。
    const videoId = Number(item.video_id) || 0;
    const actorId = Number(item.actor_id) || 0;
    // F14/P2-1：同类审核通知文案完全一样，必须把作品号显示出来，用户才能分辨点的是哪一条；
    // 没有 video_id 的历史通知明确标「未关联作品」，避免用户以为跳转成功。
    const reviewish = String(item.type || '') === 'review' || String(content).includes('通过审核');
    const target = videoId > 0
      ? `<span class="hint" data-notif-target="${videoId}" style="margin-left:6px">作品 #${videoId}</span>`
      : (reviewish ? '<span class="hint" data-notif-target="0" style="margin-left:6px">未关联作品</span>' : '');
    return `<article class="notif${item.is_read ? '' : ' unread'}" data-action="read-notification"
      data-id="${item.id}" data-type="${esc(item.type)}" data-video-id="${videoId}" data-actor-id="${actorId}">
      <span class="notif-icon ${esc(item.type)}">${meta.icon}</span>
      <div class="notif-body"><p>${esc(actor + content)}${target}</p><time>${timeAgo(item.created_at)}</time></div>
      ${item.is_read ? '' : '<span class="unread-dot"></span>'}
    </article>`;
  }).join('')}</div>`;
}

function renderNotificationFilter(filter) {
  const items = filter === 'unread'
    ? state.notifications.filter((item) => !item.is_read)
    : state.notifications;
  const list = $('#notifList');
  if (list) list.innerHTML = notificationItemsHtml(items);
}

function updateUnreadBadge(count) {
  const dot = $('#unreadDot');
  if (!dot) return;
  const n = Math.max(0, Number(count) || 0);
  dot.hidden = n === 0;
  dot.textContent = n > 9 ? '9+' : String(n);
}


/* ---------------- 直播（L1 MVP：房间 + 弹幕 + 占位流） ---------------- */

/* F10/P2-2：举报按钮固定在弹幕行末（不覆盖正文、不改变行高），默认半透明常显，
   hover/focus 提到不透明；触摸端同样常显，保证黑盒与移动端都能发现入口。 */
function liveMessagesHtml(items) {
  return (items || []).map((m) => {
    const id = Number(m.id) || 0;
    const report = id
      ? `<button class="live-msg-report" type="button" data-action="report"
           data-type="live_message" data-id="${id}" title="举报该弹幕"
           aria-label="举报该弹幕">⚑</button>`
      : '';
    return `<div class="live-msg chat-item"><b>${esc(m.user)}</b> <span class="live-msg-text">${esc(m.content)}</span>${report}</div>`;
  }).join('');
}

/* P3-2：header「弹幕 N」实时同步。后端 message_count 是累计真值，本地追加先 +1，
   2s 轮询再用真值校正；取 max 避免慢响应把数字拉回旧值。 */
function updateLiveMessageCount(count) {
  const next = Math.max(0, Number(count) || 0);
  state.liveMessageCount = Math.max(state.liveMessageCount, next);
  const el = $('#liveMsgCount');
  if (el) el.textContent = String(state.liveMessageCount);
}

/* H36 指标 5：弹幕 DOM 上限。直播间只保留最近 state.liveChatMax 条 .chat-item：
   - 超出时从头部 removeChild（先量高度，裁剪后按被裁高度补 scrollTop）；
   - 插入/裁剪前若已在底部，操作后继续贴底；用户上滚阅读历史则不动，
     只把被裁掉的头部高度从 scrollTop 里扣掉，视线位置保持不跳。
   所有追加入口（轮询、本地回显、进场提示）统一走 appendLiveChat。 */
function liveChatPinnedBottom(chat) {
  return chat.scrollHeight - chat.scrollTop - chat.clientHeight <= 8;
}

function trimLiveChat(chat, pinned) {
  const max = Math.max(1, Number(state.liveChatMax) || 120);
  let removedHeight = 0;
  while (chat.querySelectorAll('.chat-item').length > max) {
    const first = chat.querySelector('.chat-item');
    if (!first) break;
    removedHeight += first.getBoundingClientRect().height;
    chat.removeChild(first);
  }
  if (pinned) chat.scrollTop = chat.scrollHeight;
  else if (removedHeight) chat.scrollTop = Math.max(0, chat.scrollTop - removedHeight);
}

function appendLiveChat(chat, html) {
  if (!chat || !html) return;
  // Chrome 默认开启 scroll anchoring：从头部移除节点时它会自动改 scrollTop，
  // 与下面手动「减去被裁高度」叠加会双重补偿（实测阅读位置跳 720px）。
  // 这里显式关闭，滚动位置只由 trimLiveChat 一处负责。
  chat.style.overflowAnchor = 'none';
  const pinned = liveChatPinnedBottom(chat);
  chat.insertAdjacentHTML('beforeend', html);
  trimLiveChat(chat, pinned);
}

/* P3-1：弹幕按 message id 去重后追加。发送回调与 2s 轮询共用同一入口：
   本地插入先把 id 记入 liveSeenIds，轮询再次拉到同一条时被过滤，避免一条弹幕渲染两行。 */
function appendLiveMessages(items) {
  const fresh = [];
  (items || []).forEach((message) => {
    const id = Number(message && message.id) || 0;
    if (!id) return;
    if (id > state.liveLastId) state.liveLastId = id;
    if (state.liveSeenIds.has(id)) return;
    state.liveSeenIds.add(id);
    fresh.push(message);
  });
  if (!fresh.length) return 0;
  const chat = $('#liveChat');
  if (!chat) return 0;
  appendLiveChat(chat, liveMessagesHtml(fresh));
  updateLiveMessageCount(state.liveMessageCount + fresh.length);
  return fresh.length;
}

/* P3-1：Enter 与「发送」按钮共用的唯一发送入口。
   - 发送中（state.liveSending）直接忽略，连按 Enter 或 Enter+点按只提交一次；
   - 成功才清空输入并本地回显；失败保留原文，用户可直接重试；
   - 未登录时 api() 的 401 仍由 catch 转成「发送失败：请先登录」toast。 */
function sendLiveMessage(rawId) {
  const id = Number(rawId) || 0;
  const input = $('#liveInput');
  const content = input ? input.value.trim() : '';
  if (!id || !content || state.liveSending) return;
  state.liveSending = true;
  api(`/api/live/${id}/messages`, { method: 'POST', body: JSON.stringify({ content }) })
    .then((data) => {
      if (input && input.isConnected) input.value = '';
      if (data && data.message) appendLiveMessages([data.message]);
    })
    .catch((error) => toast('发送失败：' + error.message, 'err'))
    .finally(() => { state.liveSending = false; });
}

/* L3：在线数 = 后端 60s 内活跃 distinct user_id 数，是近似值，不是真实并发观众。 */
function liveViewerText(count) {
  return `在线 ${Math.max(0, Number(count) || 0)} 人`;
}

/* L4：在线列表沿用同一条 60s 活跃窗口（后端 ListLiveViewers），
   前 5 个头像/昵称直出，hover 用 title 显示完整昵称，点击「查看全部」弹层看前 20。 */
const LIVE_VIEWERS_PREVIEW = 5;
const LIVE_VIEWERS_LIMIT = 20;

function liveViewerName(viewer) {
  return String((viewer && viewer.nickname) || ('用户' + ((viewer && viewer.user_id) || 0)));
}

function liveViewerChipHtml(viewer) {
  const name = liveViewerName(viewer);
  return `<span class="live-viewer-chip" title="${esc(name)}（最近 60s 活跃）">${
    avatar(name, asset(viewer && viewer.avatar), 'live-viewer-avatar')}<span class="live-viewer-name">${esc(name)}</span></span>`;
}

function liveViewerStripHtml(items) {
  const top = (items || []).slice(0, LIVE_VIEWERS_PREVIEW);
  return `${top.map(liveViewerChipHtml).join('')}
    <button class="ghost-btn live-viewers-more" type="button" data-action="live-viewers-all">查看全部</button>`;
}

/* 只更新当前仍挂着的那个房间，避免慢响应把旧房间的数字写到新页面。 */
function updateLiveViewerCount(id, count) {
  if (!state.route || state.route.name !== 'live' || Number(state.route.id) !== Number(id)) return;
  state.liveViewerCount = Math.max(0, Number(count) || 0);
  const el = $('#liveViewers');
  if (el) el.textContent = liveViewerText(state.liveViewerCount);
}

/* L4：把 viewers 接口结果落到房间页（在线数 + 前 5 头像条 + 新观众进场提示）。
   announce=false 只用于首次快照：只建立 known 集合，不把已在线观众逐条播报，
   否则刚进房间会一次性刷出十几条「XX 进入直播间」。 */
function applyLiveViewers(id, payload, announce) {
  if (!state.route || state.route.name !== 'live' || Number(state.route.id) !== Number(id)) return;
  const items = (payload && payload.items) || [];
  state.liveViewers = items;
  if (payload && payload.viewer_count != null) updateLiveViewerCount(id, payload.viewer_count);
  else updateLiveViewerCount(id, items.length);
  const strip = $('#liveViewerStrip');
  if (strip) strip.innerHTML = liveViewerStripHtml(items);
  const known = state.liveKnownViewers;
  const fresh = items.filter((viewer) => !known.has(Number(viewer.user_id)));
  items.forEach((viewer) => known.add(Number(viewer.user_id)));
  if (!announce || !state.liveViewersInit) {
    state.liveViewersInit = true;
    return;
  }
  if (!fresh.length) return;
  const chat = $('#liveChat');
  if (!chat) return;
  // 进场提示只本地生成、不写库：它属于「这一刻的界面反馈」，写库只会给弹幕/消息表制造噪音。
  appendLiveChat(chat, fresh.map((viewer) =>
    `<div class="live-msg live-sys chat-item">${esc(liveViewerName(viewer))} 进入直播间</div>`).join(''));
}

/* 「查看全部」弹层：实时再拉一次前 20，避免拿 2s 前的旧快照。 */
function openLiveViewersDialog(id) {
  api(`/api/live/${id}/viewers?limit=${LIVE_VIEWERS_LIMIT}`)
    .then((data) => {
      if (!state.route || state.route.name !== 'live' || Number(state.route.id) !== Number(id)) return;
      const items = (data && data.items) || [];
      state.liveViewers = items;
      const rows = items.map((viewer) => {
        const name = liveViewerName(viewer);
        return `<li class="live-viewer-row">${avatar(name, asset(viewer.avatar), 'live-viewer-avatar')}
          <span class="live-viewer-row-name">${esc(name)}</span>
          <span class="live-viewer-row-seen">${viewer.last_seen ? timeAgo(viewer.last_seen) + '活跃' : ''}</span></li>`;
      }).join('') || '<li class="live-viewer-empty">暂无观众</li>';
      closeModal();
      const backdrop = document.createElement('div');
      backdrop.id = 'liveViewersModal';
      backdrop.className = 'live-viewers-modal';
      backdrop.innerHTML = `<section class="live-viewers-panel" role="dialog" aria-label="在线观众">
        <header><h2>在线观众<span class="live-viewers-sub">最近 60s 活跃 · 最多 20 人</span></h2>
          <button class="ghost-btn" type="button" data-action="live-viewers-close">关闭</button></header>
        <ul class="live-viewer-list">${rows}</ul></section>`;
      document.body.appendChild(backdrop);
    })
    .catch((error) => toast('观众列表加载失败：' + error.message, 'err'));
}

async function liveListPage() {
  const data = await api('/api/live/rooms?limit=30');
  const rooms = data.items || [];
  const cards = rooms.map((room) => `
    <a class="live-card" href="#/live/${room.id}">
      <span class="live-badge">LIVE</span>
      <b>${esc(room.title)}</b>
      <span class="live-meta">@${esc(room.host)} · 弹幕 ${room.message_count}</span>
      <span class="live-viewers">${liveViewerText(room.viewer_count)}</span>
    </a>`).join('') || emptyView('📺', '暂无直播', '当前没有正在直播的房间，登录后可开播。', '');
  const start = AUTH.token
    ? `<section style="${panelStyle()}">
        <h2 style="font-size:15px;margin:0 0 8px">开播</h2>
        <input id="liveTitle" maxlength="30" placeholder="直播标题（1-30 字）" />
        <div class="form-actions"><button class="primary-btn" type="button" data-action="live-start">开始直播</button></div>
        <p class="hint">点「开始直播」时才请求摄像头权限并开始推流；没有摄像头或需要分享屏幕时，进房间点「摄像头开播」/「屏幕共享开播」手动重试。只看直播不会请求摄像头。房间地址加 <code>?hls=1</code> 可观看主播的 HLS 画面；<code>?demo=1</code> 是占位视频演示入口（默认不加载）。</p>
      </section>`
    : loginPrompt('登录后可开播');
  return `<div class="page-head"><div><h1>直播</h1></div>
      <span class="count">${rooms.length} 个直播间</span></div>
    ${start}
    <div class="live-list">${cards}</div>`;
}

/* U16：hls_url 只接受 http(s) 绝对地址或以 / 开头的同源路径，避免把
   javascript:/data: 之类的值塞进 hls.js；非法值静默回退本地切片。 */
function normalizeHlsUrl(raw) {
  const value = String(raw || '').trim();
  if (!value) return '';
  if (/^https?:\/\//i.test(value) || value.startsWith('/')) return value;
  return '';
}

async function liveRoomPage(id, hlsDemo = false, hlsUrl = '', demoMode = false) {
  const room = await api(`/api/live/${id}`);
  const isHost = AUTH.user && Number(room.host_id) === Number(AUTH.user.id);
  const live = room.status === 'live';
  // H33：观众默认优先 WHEP（WebRTC 低延迟），失败自动回退 HLS；
  // ?hls=1 / ?hls_url= 显式强制 HLS（调试/兼容），?demo=1 走占位视频不拉流。
  const forceHls = Boolean(hlsDemo) || Boolean(normalizeHlsUrl(hlsUrl));
  const autoWhep = Boolean(!isHost && live && !forceHls && !demoMode);
  const autoHls = Boolean(!isHost && live && !autoWhep);
  const showHls = Boolean(hlsDemo && live) || autoHls;
  const showWhep = autoWhep;
  // 进直播间只读房间状态，绝不自动 getUserMedia（主播/观众都一样）。
  // 开播也不采集：进房后由主播手动点「摄像头开播/屏幕共享开播」才 getUserMedia。
  state.liveIsHost = Boolean(isHost);
  state.liveHostId = Number(room.host_id) || 0;
  // H11：兜底——落到不是自己主持的直播间时，本机残留的推流必须停。
  // 串房顶流就是因为「在上一个房间开的共享」跟着路由进了别人的直播间。
  if (!isHost && state.liveCamera) {
    stopCameraPublish();
    stopLiveHeartbeat();
    toast('已停止你房间的推流', 'ok');
  }
  // U16：带 hls_url 时播真实推流（MediaMTX），不带则保持 U13 的本地切片。
  const customHls = showHls ? normalizeHlsUrl(hlsUrl) : '';
  state.liveHlsRequested = showHls;
  state.liveHlsExplicit = Boolean(hlsDemo);
  state.liveHlsUrl = customHls;
  // H33：进房时确定一次 WHEP 地址；空串表示当前环境没有可用的 WHEP 入口
  // （本地 30080 没有 /whep 反代，server/** 只读），观众直接走 HLS，
  // 不发无谓的 404 探测；公网 https 页面走同源 /whep 反代。
  state.liveWhepUrl = showWhep ? liveWhepUrl() : '';
  state.liveWhepRequested = Boolean(state.liveWhepUrl);
  state.liveLastId = 0;
  state.liveActive = live;
  state.liveMessageCount = Math.max(0, Number(room.message_count) || 0);
  state.liveViewers = [];
  state.liveViewerCount = Number(room.viewer_count) || 0;
  state.liveKnownViewers = new Set();
  state.liveViewersInit = false;
  state.liveSeenIds = new Set();
  let items = [];
  if (live) {
    // L4：弹幕与在线列表并行拉取；viewers 失败不阻塞看播（列表退化为空，2s 轮询会重试）。
    const [messageData, viewerData] = await Promise.all([
      api(`/api/live/${id}/messages?after_id=0&limit=50`),
      api(`/api/live/${id}/viewers?limit=${LIVE_VIEWERS_LIMIT}`).catch(() => null),
    ]);
    items = messageData.items || [];
    if (items.length) state.liveLastId = items[items.length - 1].id;
    if (viewerData) {
      state.liveViewers = viewerData.items || [];
      state.liveViewerCount = Math.max(0, Number(viewerData.viewer_count) || 0);
      state.liveKnownViewers = new Set(state.liveViewers.map((viewer) => Number(viewer.user_id)));
      state.liveViewersInit = true;
    }
    // L3/L4：进入直播间打一次 join 心跳。失败静默：join 只影响计数与在线列表，
    // 404/409（刚好结束）/网络抖动都不该阻塞看播或弹错。
    // H11：主播不写观众行——主播由心跳维持房间在线，在线人数在后端统一 +1；
    // 若主播也 join，会把主播算成观众，+1 后就会多算一人。
    if (AUTH.token && !isHost) {
      api(`/api/live/${id}/join`, { method: 'POST' })
        .then((data) => {
          if (!state.route || state.route.name !== 'live' || Number(state.route.id) !== Number(id)) return;
          if (data && data.viewer_count != null) updateLiveViewerCount(id, data.viewer_count);
          const me = meId();
          if (!me || !AUTH.user) return;
          const alreadyKnown = state.liveKnownViewers.has(me);
          state.liveKnownViewers.add(me);
          if (!state.liveViewers.some((viewer) => Number(viewer.user_id) === me)) {
            state.liveViewers = [{
              user_id: me,
              nickname: AUTH.user.nickname,
              avatar: AUTH.user.avatar,
              last_seen: Math.floor(Date.now() / 1000),
            }, ...state.liveViewers].slice(0, LIVE_VIEWERS_LIMIT);
            const stripNow = $('#liveViewerStrip');
            if (stripNow) stripNow.innerHTML = liveViewerStripHtml(state.liveViewers);
          }
          // 自己进场提示只本地生成、不写库；主播进入自己的房间不播报，避免刷屏噪音。
          if (isHost || alreadyKnown) return;
          const chat = $('#liveChat');
          if (chat) {
            appendLiveChat(chat,
              `<div class="live-msg live-sys chat-item">${esc(AUTH.user.nickname || ('用户' + me))} 进入直播间</div>`);
          }
        })
        .catch(() => {});
    }
  }
  // 首屏弹幕随模板一次性渲染，登记 id 后，轮询/发送只追加未见过的。
  state.liveSeenIds = new Set(
    (items || []).map((message) => Number(message.id)).filter((value) => value > 0));
  const viewers = live
    ? `<span class="live-viewers" id="liveViewers">${liveViewerText(state.liveViewerCount)}</span>
      <div class="live-viewer-strip" id="liveViewerStrip">${liveViewerStripHtml(state.liveViewers)}</div>` : '';
  const endBtn = live && isHost
    ? `<button class="ghost-btn" type="button" data-action="live-end" data-id="${id}">结束直播</button>` : '';
  // U25/F22：只有主播本人、且房间在直播中才显示推流入口。
  // F22：摄像头与屏幕共享并排；屏幕共享不依赖物理摄像头，作为无设备/被占用时的 fallback。
  const publishMode = state.liveCamera ? state.liveCamera.mode : '';
  const cameraBtn = live && isHost
    ? `<button class="ghost-btn live-camera-btn" type="button" data-action="live-camera"
        data-id="${id}" id="liveCameraBtn">${publishMode === 'camera' ? '停止摄像头' : '摄像头开播'}</button>
      <button class="ghost-btn live-screen-btn" type="button" data-action="live-screen"
        data-id="${id}" id="liveScreenBtn">${publishMode === 'screen' ? '停止共享' : '屏幕共享开播'}</button>`
    : '';
  // F14/P3-2：房间级举报只在直播中显示；已结束场次不能再举报（弹幕级举报不受影响）。
  const reportLiveBtn = live
    ? `<button class="ghost-btn live-report-btn" type="button" data-action="report"
    data-type="live_session" data-id="${id}" data-label="${esc(room.title)}">举报直播</button>`
    : '';
  const input = live
    ? (AUTH.token
      ? `<div class="live-input"><input id="liveInput" maxlength="200" placeholder="发弹幕…" />
        <button class="primary-btn" type="button" data-action="live-send" data-id="${id}">发送</button></div>`
      // F14/C-P2：游客输入框前置禁用并给「去登录」，不再等点发送才弹「请先登录」。
      : `<div class="live-input live-input-guest"><input id="liveInput" maxlength="200"
          placeholder="登录后参与互动" disabled />
        <a class="ghost-btn" href="#/login">去登录</a></div>`)
    : '';
  // U25：HLS 仅在显式 ?hls=1 时启用；G0 默认不加载占位 mp4，只有 ?demo=1 的
  // 明确演示入口保留循环占位视频。其余情况用静态提示覆盖播放器，避免「假直播」。
  const hlsSrc = customHls || asset(cameraHlsSrc());
  // G0：默认 ?hls=1 只播真实摄像头 HLS，不再回退旧本地演示切片——否则主播
  // 没推流时又会看到「假画面」。demo 演示入口走 mp4，不经过这里。
  const hlsFallback = '';
  // 关键：推流中（摄像头/屏幕共享已成功）时，渲染不能把 badge/占位重置成「未开启」；
  // 否则每次弹幕轮询触发的 render 都会刷掉 LIVE 状态，主播会以为没推流。
  const publishing = Boolean(state.liveCamera
    && (state.livePublishState === 'live' || state.livePublishState === 'recovering'));
  const recovering = state.livePublishState === 'recovering';
  const waitText = !live
    ? '直播已结束'
    : (publishing
      ? ''
      : (isHost
        ? '摄像头未开启（点上方「摄像头开播」）'
        : '主播还未开启画面'));
  let stage;
  if (demoMode) {
    // 显式演示入口：只有 ?demo=1 才播占位 mp4，用于离线演示/录屏。
    stage = `<video class="live-video" id="livePlayer" src="${esc(asset('media/videos/v001.mp4'))}" autoplay loop muted playsinline></video>
      <span class="live-state" id="liveState">${live ? 'LIVE · 占位流（演示）' : '直播已结束'}</span>`;
  } else if (showHls || showWhep) {
    // H33：观众 WHEP 与 HLS 共用一个 <video>；data-hls-src 保留给回退用。
    stage = `<video class="live-video" id="livePlayer" data-hls-src="${esc(hlsSrc)}"
        data-hls-fallback="${esc(hlsFallback)}" data-hls-origin="${customHls ? 'mediamtx' : 'local'}"
        data-whep-requested="${showWhep ? '1' : '0'}" data-whep-active="0"
        autoplay muted playsinline></video>
      <div class="live-placeholder" id="livePlaceholder"${publishing ? ' hidden' : ''}><p id="livePlaceholderText">${!live ? '直播已结束' : (publishing ? '' : (showWhep ? '正在连接主播画面…' : (autoHls && !hlsDemo ? '主播还未开启画面' : '正在连接主播画面…')))}</p></div>
      <span class="live-state live-state-hls" id="liveState">${!live ? '直播已结束' : (publishing ? 'LIVE · 摄像头推流中（WHIP）' : (showWhep ? '正在连接主播画面…' : '等待主播画面'))}</span>`;
  } else {
    stage = `<video class="live-video" id="livePlayer" autoplay muted playsinline></video>
      <div class="live-placeholder" id="livePlaceholder"${publishing ? ' hidden' : ''}>
        <p id="livePlaceholderText">${esc(waitText)}</p>
        ${live && !isHost && !publishing ? '<p class="live-placeholder-sub">主播开启画面后，可在地址后加 ?hls=1 观看 HLS</p>' : ''}
      </div>
      <span class="live-state" id="liveState">${!live ? '直播已结束' : (publishing
        ? (recovering ? `推流中断，正在恢复…（${state.liveWhipRecoverAttempt}/${RECOVER_MAX_ATTEMPTS}）` : 'LIVE · 摄像头推流中（WHIP）')
        : '等待主播画面')}</span>`;
  }
  const hlsNote = (showHls || showWhep)
    ? `<p class="live-hls-note" id="liveHlsNote">${showWhep
        ? '数据源：WebRTC（WHEP）低延迟直连 MediaMTX；不可用时自动回退 HLS。'
        : (customHls
          ? '数据源：MediaMTX 真实推流（RTMP/WHIP→HLS）；仅本机演示地址，失败显示「暂无画面」。'
          : '数据源：主播摄像头 → WHIP → MediaMTX → douyin 静态 HLS；没有真实流时显示「暂无画面」。')}</p>`
    : '';
  // G1：已结束且本场生成过回放时，结束页给出「看回放」入口（跳 #/video/<id>）。
  const replayId = Number(room.replay_video_id) || 0;
  const replayEntry = !live && replayId > 0
    ? `<div class="live-replay-entry"><a class="primary-btn" id="liveReplayLink"
        href="#/video/${replayId}">看回放</a></div>`
    : '';
  return `<div class="page-head"><div><h1>${esc(room.title)}</h1>
      <p>@${esc(room.host)} · ${live ? '直播中' : '直播已结束'} · 弹幕 <span id="liveMsgCount">${state.liveMessageCount}</span></p></div>
      <div class="live-head-actions">${viewers}${cameraBtn}${reportLiveBtn}${endBtn}</div></div>
    <div class="live-stage">${stage}</div>
    ${hlsNote}
    ${replayEntry}
    <div class="live-chat" id="liveChat">${liveMessagesHtml(items)}</div>
    ${input}`;
}

async function livePage(route) {
  const id = Number(route.id) || 0;
  if (!id) return liveListPage();
  return liveRoomPage(id, route.query.get('hls') === '1',
    route.query.get('hls_url') || '', route.query.get('demo') === '1');
}

/* U25：摄像头开播。默认 WHIP 信令地址：本机演示直连 MediaMTX 8889（只监听
   127.0.0.1）；H3 起 https 公网页面改走同源 /whip 代理，避免 https 页面里
   127.0.0.1 指向访问者自己的机器（手机必失败）以及混合内容拦截。
   仍可用 ?whip_url= 覆盖（跨域时由 MediaMTX / 代理返回 CORS 头）。 */
/* MediaMTX 的 hlsDirectory 只在切流时写 playlist（H8 实测落后 1h 以上），
   本地 /media/live/live/demo/index.m3u8 是旧静态副本；本地与公网统一走同源
   /hls/ 反代，由 30080 转发到 MediaMTX 8888 的实时端点（handlers.cpp ProxyHls）。 */
const CAMERA_HLS_SRC = '/hls/live/demo/index.m3u8';
/* 选 HLS 地址：本地与公网都读实时反代，不再回退落盘副本。 */
function cameraHlsSrc() {
  // Windows 本地版（如 http://127.0.0.1:30091）没有 /hls 反代：直连 MediaMTX 的 HLS 8888。
  // Linux 生产（30080/30001）走 TLS 代理的 /hls 分流，仍用相对路径。
  const host = window.location.hostname;
  const port = window.location.port;
  const isLocal = host === 'localhost' || host === '127.0.0.1';
  if (isLocal && port && port !== '30080') {
    return 'http://127.0.0.1:8888/live/demo/index.m3u8';
  }
  return CAMERA_HLS_SRC;
}
const DEFAULT_WHIP_URL = 'http://127.0.0.1:8889/live/demo/whip';
const WHIP_PROXY_PATH = '/whip/live/demo/whip';

function defaultWhipUrl() {
  const { protocol, hostname, origin } = window.location;
  const isLocal = hostname === 'localhost' || hostname === '127.0.0.1';
  if (protocol === 'https:' && !isLocal) return origin + WHIP_PROXY_PATH;
  return DEFAULT_WHIP_URL;
}

function liveWhipUrl() {
  const raw = (state.route && state.route.query && state.route.query.get('whip_url')) || '';
  const url = raw
    ? (/^https?:\/\//i.test(raw) ? raw : '')
    : defaultWhipUrl();
  // 验收钩子：verify_h3.py 读取前端最终采用的 WHIP 地址。
  window.__whipUrl = url;
  return url;
}

/* WHIP 是非 trickle 协议：必须等 ICE 收集完成再把 SDP 交给 MediaMTX，
   否则 offer 里没有 candidate，服务端会以 400 invalid SDP 拒绝。 */
function waitIceGathering(pc, timeoutMs) {
  if (pc.iceGatheringState === 'complete') return Promise.resolve();
  return new Promise((resolve) => {
    let timer = 0;
    const finish = () => {
      pc.removeEventListener('icegatheringstatechange', check);
      window.clearTimeout(timer);
      resolve();
    };
    const check = () => {
      if (pc.iceGatheringState === 'complete') finish();
    };
    pc.addEventListener('icegatheringstatechange', check);
    timer = window.setTimeout(finish, timeoutMs);
  });
}

/* F22：错误类型 → 可执行提示。原先把「无设备 / 权限拒绝 / 被占用」合并成
   一句「未检测到摄像头或权限被拒」，用户不知道该开权限还是换设备；这里逐类
   映射，并直接告诉用户可用「屏幕共享开播」绕过物理摄像头。 */
const CAMERA_ERROR_HINTS = {
  NotFoundError: '未检测到摄像头，可改用屏幕共享',
  NotAllowedError: '摄像头权限被拒绝，请点地址栏左侧的摄像头图标允许',
  NotReadableError: '摄像头被其他程序占用',
  OverconstrainedError: '摄像头不支持当前参数',
};

function cameraErrorMessage(error) {
  const hint = CAMERA_ERROR_HINTS[error && error.name];
  if (hint) return hint;
  return '摄像头启动失败：' + (error && error.message ? error.message : '未知错误');
}

function screenErrorMessage(error) {
  if (!error) return '屏幕共享启动失败：未知错误';
  if (error.name === 'NotAllowedError') return '屏幕共享已取消或权限被拒绝';
  if (error.name === 'NotFoundError') return '未找到可共享的屏幕';
  if (error.name === 'NotSupportedError') return '当前浏览器不支持屏幕共享';
  return '屏幕共享启动失败：' + (error.message || '未知错误');
}

function stopStreamTracks(stream) {
  (stream && stream.getTracks ? stream.getTracks() : []).forEach((track) => {
    try { track.stop(); } catch (error) { /* 轨道已停止 */ }
  });
}

/* F22：把「拿流」与「推流」拆开。摄像头 / 屏幕共享只负责拿到 MediaStream，
   WHIP 链路统一走 startWhipPublish，保证 H264、只推视频的约束对两条链路一致。 */
async function acquireCameraStream() {
  // F14：纯 HTTP 公网页面没有 mediaDevices（非安全上下文），不能说成「没摄像头/没权限」。
  if (window.isSecureContext === false || !navigator.mediaDevices
      || !navigator.mediaDevices.getUserMedia) {
    throw new Error('当前页面是 HTTP，浏览器禁止摄像头；请用 https:// 或 http://127.0.0.1 访问');
  }
  // 2026-12-03：按抖音默认档位——720p30（不请求 2K/60fps，避免编码/网络延迟）。
  return navigator.mediaDevices.getUserMedia({
    video: {
      width: { ideal: 1280 },
      height: { ideal: 720 },
      frameRate: { ideal: 30, max: 30 },
    },
    audio: true,
  });
}

async function acquireDisplayStream() {
  if (window.isSecureContext === false || !navigator.mediaDevices
      || !navigator.mediaDevices.getDisplayMedia) {
    throw new Error('当前浏览器不支持屏幕共享，请改用摄像头开播');
  }
  // 只取视频：屏幕共享通常没有音频可采，音频本来也不进 WHIP。
  // H36：屏幕共享请求 1080p（ideal=1920x1080，max 同为 1080p），由浏览器按屏幕
  // 实际尺寸给最佳；30fps 不变。屏幕文字/UI 多，编码侧配合 contentHint='detail'
  // 与 maintain-resolution，避免「为了省码率把字糊掉」。
  return navigator.mediaDevices.getDisplayMedia({
    video: {
      width: { ideal: 1920, max: 1920 },
      height: { ideal: 1080, max: 1080 },
      frameRate: { ideal: 30, max: 30 },
    },
  });
}

/* 按钮文案随推流状态切换；停止 / 共享结束 / 失败时调用，避免「已停止但仍显示
   停止摄像头」的错位。 */
// 诊断入口：F12 Console 输入 __liveDiag() 可看到推流相关状态（用户排障用）。
window.__liveDiag = () => ({
  route: state.route,
  liveActive: state.liveActive,
  liveIsHost: state.liveIsHost,
  liveHostId: state.liveHostId,
  myUserId: AUTH.user && AUTH.user.id,
  hasCamera: Boolean(state.liveCamera),
  cameraSessionId: state.liveCamera && state.liveCamera.sessionId,
  cameraMode: state.liveCamera && state.liveCamera.mode,
  pcState: state.liveCamera && state.liveCamera.pc && state.liveCamera.pc.connectionState,
  publishState: state.livePublishState,
  publishing: state.livePublishing,
  recoverAttempt: state.liveWhipRecoverAttempt,
  recovery: window.__liveRecovery || null,
  badge: (document.querySelector('#liveState') || {}).textContent || '',
  appJs: (document.querySelector('script[src*="app.js"]') || {}).src || '',
});

/* H42 测试钩子：模拟 ICE 通路断开（仅 verify_publish_recovery.py 调用）。
   真实断流时浏览器把 connectionState 置为 failed；这里在实例上遮蔽该只读
   属性并派发 connectionstatechange，让页面走与真实断流完全相同的监听/恢复
   路径。标记 __h42SkipIceRestart 表示底层已不可协商，直接验证「重建 PC」兜底。
   生产代码不会调用它。 */
window.__forcePcFail = (dispatchEvent = true) => {
  const current = state.liveCamera;
  if (!current || !current.pc) return false;
  const target = current.pc;
  target.__h42SkipIceRestart = true;
  try {
    Object.defineProperty(target, 'connectionState', {
      configurable: true,
      get: () => 'failed',
    });
  } catch (error) {
    return false;
  }
  // dispatchEvent=false：不派发事件，模拟「事件丢失」，由 10s 心跳兜底发起恢复。
  if (dispatchEvent) target.dispatchEvent(new Event('connectionstatechange'));
  return true;
};

function updatePublishButtons() {
  const mode = state.liveCamera ? state.liveCamera.mode : '';
  const camera = $('#liveCameraBtn');
  const screen = $('#liveScreenBtn');
  if (camera) {
    camera.textContent = mode === 'camera' ? '停止摄像头' : '摄像头开播';
    camera.disabled = false;
  }
  if (screen) {
    screen.textContent = mode === 'screen' ? '停止共享' : '屏幕共享开播';
    screen.disabled = false;
  }
}

/* H2：连接中禁用两个推流按钮，避免连点启动第二条 getUserMedia/WHIP。 */
function setPublishButtonsBusy(mode) {
  const camera = $('#liveCameraBtn');
  const screen = $('#liveScreenBtn');
  if (camera) {
    camera.disabled = true;
    if (mode === 'camera') camera.textContent = '连接中…';
  }
  if (screen) {
    screen.disabled = true;
    if (mode === 'screen') screen.textContent = '选择中…';
  }
}

/* H2：WHIP 连接超时。10s 覆盖 ICE 收集 + 信令 fetch + DTLS 建链；局域网内
   正常 1~2s 完成，超过 10s 基本是 UDP 被拦 / 端口没转发，继续等没有意义。 */
const WHIP_CONNECT_TIMEOUT_MS = 10000;

function livePublishFailureToast(mode) {
  return mode === 'screen'
    ? '屏幕共享连接失败，请检查权限或改用『摄像头开播』'
    : '摄像头连接失败，请检查权限或改用『屏幕共享开播』';
}

function clearWhipTimer() {
  if (state.liveWhipTimer) {
    window.clearTimeout(state.liveWhipTimer);
    state.liveWhipTimer = 0;
  }
}

/* H2：WHIP 失败收尾（超时 / connectionState=failed / 信令错误共用）。
   必须释放轨道、关 peer connection、恢复两个按钮并给出下一步动作，
   不能停在「连接中」或只报「连接中断」。
   H42：options.badgeText/placeholderText 供「断流后 3 次恢复失败」使用——
   必须显示「推流已断开」而不是含糊的「连接失败」，UI 与真实状态一致。 */
function failCameraPublish(mode, message, options) {
  const opts = options || {};
  clearWhipTimer();
  state.livePublishState = 'failed';
  state.liveWhipRecoverAttempt = 0;
  window.__h11PublishMode = '';
  const current = state.liveCamera;
  state.liveCamera = null;
  if (current) {
    try { current.pc.close(); } catch (error) { /* 已关闭 */ }
    stopStreamTracks(current.stream);
  }
  const video = $('#livePlayer');
  if (video) {
    video.dataset.cameraActive = '0';
    if (!state.liveHlsRequested) video.srcObject = null;
  }
  const badge = $('#liveState');
  if (badge && (state.liveIsHost || !state.liveHlsRequested)) {
    badge.textContent = opts.badgeText
      || (mode === 'screen' ? '屏幕共享连接失败' : '摄像头连接失败');
    badge.className = 'live-state';
  }
  const placeholder = $('#livePlaceholder');
  if (placeholder && !state.liveHlsRequested) {
    placeholder.hidden = false;
    const text = $('#livePlaceholderText');
    if (text) {
      text.textContent = opts.placeholderText || (mode === 'screen'
        ? '屏幕共享连接失败，可改用「摄像头开播」'
        : '摄像头连接失败，可改用「屏幕共享开播」');
    }
  }
  updatePublishButtons();
  toast(message || livePublishFailureToast(mode), 'err');
}

/* H2：只有 pc.connectionState === 'connected' 才算推流成功。
   iceGatheringState 只代表本地候选收集完成（即使服务端不可达也会 complete），
   不能当连接结果；WHIP 返回 answer 也只证明信令成功，不代表媒体通路已建立。 */
function markWhipLive(pc, opts) {
  if (!state.liveCamera || state.liveCamera.pc !== pc) return;
  if (state.livePublishState === 'live') return;
  clearWhipTimer();
  state.livePublishState = 'live';
  const video = $('#livePlayer');
  if (video) video.dataset.cameraActive = '1';
  const placeholder = $('#livePlaceholder');
  if (placeholder) placeholder.hidden = true;
  const badge = $('#liveState');
  if (badge) {
    badge.textContent = opts.liveBadge || 'LIVE · 摄像头推流中（WHIP）';
    badge.className = 'live-state';
  }
  toast(opts.okToast || '推流已开始', 'ok');
  updatePublishButtons();
}

/* F22：用户点浏览器 UI 的「停止共享」时屏幕轨道触发 ended；这里主动收尾，
   不能把已结束的共享画面或黑屏留在页面上。 */
function watchScreenShareEnded(pc, stream) {
  (stream.getVideoTracks ? stream.getVideoTracks() : []).forEach((track) => {
    track.addEventListener('ended', () => {
      const current = state.liveCamera;
      if (!current || current.pc !== pc) return;
      stopCameraPublish();
      updatePublishButtons();
      toast('屏幕共享已结束，已停止推流', 'ok');
    });
  });
}

/* MediaMTX 的 HLS muxer 不支持 VP8（日志会 skipping track VP8），必须把
   WebRTC 视频限制为 H264；音频不进 WHIP（MPEG-TS HLS 只收 AAC，带 Opus 会让
   muxer 报错并丢掉视频）。
   H42：初次推流与断流恢复共用同一套配置，避免重建 PC 后协商出 VP8 导致
   观众端 HLS 黑屏。 */
function configureWhipPublisher(pc, stream, mode) {
  const videoTrack = stream.getVideoTracks()[0];
  if (!videoTrack) return null;
  // H36：屏幕共享是文字/UI，contentHint 用 'detail' 优先保细节；摄像头是运动
  // 画面，继续 'motion'（带宽优先给运动，允许静态细节降质）。
  try { videoTrack.contentHint = mode === 'screen' ? 'detail' : 'motion'; } catch (error) { /* 不支持则忽略 */ }
  const tx = pc.addTransceiver(videoTrack, { direction: 'sendonly', streams: [stream] });
  try {
    const caps = RTCRtpSender.getCapabilities('video');
    const h264 = (caps && caps.codecs ? caps.codecs : []).filter(
      (codec) => /H264/i.test(codec.mimeType || ''));
    if (h264.length) tx.setCodecPreferences(h264);
  } catch (error) { /* 不支持 setCodecPreferences 时保留浏览器默认顺序 */ }
  // H36：带宽不足时降帧率、保分辨率（maintain-resolution）——文字/UI 糊了不可读；
  // 4.5Mbps 上限覆盖 1080p30 桌面内容，同时给公网 TCP 隧道留余量。
  // 浏览器不支持该参数时忽略，不阻塞推流；__whipParams 供验收脚本读取实际生效值。
  try {
    const params = tx.sender.getParameters();
    params.degradationPreference = 'maintain-resolution';
    if (params.encodings && params.encodings.length) {
      params.encodings[0].maxBitrate = 4500000;
      params.encodings[0].maxFramerate = 30;
    }
    const applied = tx.sender.setParameters(params);
    if (applied && typeof applied.catch === 'function') applied.catch(() => {});
    window.__whipParams = {
      mode,
      contentHint: videoTrack.contentHint,
      degradationPreference: params.degradationPreference,
      maxBitrate: params.encodings && params.encodings[0] ? params.encodings[0].maxBitrate : null,
      maxFramerate: params.encodings && params.encodings[0] ? params.encodings[0].maxFramerate : null,
    };
  } catch (error) { /* 浏览器不支持 setParameters 时忽略 */ }
  return tx;
}

/* H42：断流检测 + 自动恢复常量。用户报「直播一段时间自己断，主播 UI 仍 LIVE，
   MediaMTX 无 publisher」——根因是 connectionstatechange 在 connected（settled）
   后直接 return，后续 disconnected/failed 全被忽略。这里把「推流生命周期监听」
   与「初次握手」解耦：connected 后继续监听，disconnected 宽限 3s（ICE 抖动常
   自愈），failed 立即恢复；恢复先 ICE restart + 重 POST 同一 WHIP URL，失败再
   重建 PC；最多 3 次、退避 1s/2s/4s；全失败必须显式提示，UI 不能假装 LIVE。 */
const RECOVER_MAX_ATTEMPTS = 3;
const RECOVER_BACKOFF_MS = [1000, 2000, 4000];
const RECOVER_GRACE_MS = 3000;
const RECOVER_CONNECT_TIMEOUT_MS = 8000;
const PUBLISH_HEARTBEAT_MS = 10000;

/* 主播侧：MediaStream → RTCPeerConnection → POST application/sdp。
   摄像头与屏幕共享共用同一条 WHIP/H264/只推视频链路。H2 起返回 true 仅代表
   peer connection 已 connected（不是「answer 回来了」）；失败 / 10s 超时统一
   走 failCameraPublish 收尾并恢复两个按钮。 */
async function startWhipPublish(stream, options) {
  const opts = options || {};
  const mode = opts.mode === 'screen' ? 'screen' : 'camera';
  const video = $('#livePlayer');
  if (!video) { stopStreamTracks(stream); return false; }
  const badge = $('#liveState');
  const restoreBadge = () => {
    if (!badge) return;
    badge.textContent = opts.restoreText || '';
    badge.className = opts.restoreClass || '';
  };
  if (!stream || !stream.getVideoTracks || !stream.getVideoTracks().length) {
    stopStreamTracks(stream);
    restoreBadge();
    toast('没有可推流的视频轨道，请重试', 'err');
    return false;
  }
  video.removeAttribute('src');
  video.loop = false;
  video.muted = true;
  video.srcObject = stream;
  video.dataset.cameraActive = '0';
  video.play().catch(() => {});
  let pc = new RTCPeerConnection({ iceServers: [] });
  // sessionId：主播切到其他路由时心跳仍要打在这个房间上（见 startLiveHeartbeat）。
  state.liveCamera = { pc, stream, mode,
    sessionId: Number(state.route && state.route.id) || 0 };
  // H11 验收钩子：推流模式（'' = 未推流），供 verify_h11.py 断言「进别人房间后已停」。
  window.__h11PublishMode = mode;
  state.livePublishState = 'connecting';
  if (mode === 'screen') watchScreenShareEnded(pc, stream);
  configureWhipPublisher(pc, stream, mode);
  let settled = false;
  let settle;
  const settledPromise = new Promise((resolve) => { settle = resolve; });
  const controller = new AbortController();
  const cancel = () => finishSettled(false);
  function finishSettled(ok) {
    if (settled) return false;
    settled = true;
    clearWhipTimer();
    if (state.liveWhipCancel === cancel) state.liveWhipCancel = null;
    settle(ok);
    return true;
  }
  state.liveWhipCancel = cancel;
  const failOnce = () => {
    if (!finishSettled(false)) return;
    try { controller.abort(); } catch (error) { /* 已中止 */ }
    failCameraPublish(mode, livePublishFailureToast(mode));
  };
  /* ---------------- H42：断流检测与自动恢复 ---------------- */
  let recovering = false;
  let recoverAttempts = 0;
  let recoverTimer = 0;
  let graceTimer = 0;
  let heartbeatTimer = 0;
  let recoverAbort = null;

  const publishActive = () => Boolean(state.liveCamera)
    && state.liveCamera.pc === pc
    && state.livePublishState !== 'failed'
    && state.livePublishState !== 'idle';

  const setBadgeText = (text) => {
    const el = $('#liveState');
    if (el) { el.textContent = text; el.className = 'live-state'; }
  };

  const clearGrace = () => {
    if (graceTimer) { window.clearTimeout(graceTimer); graceTimer = 0; }
  };

  function finishRecovery(method) {
    if (!recovering) return;
    const attempts = recoverAttempts;
    recovering = false;
    recoverAttempts = 0;
    state.liveWhipRecoverAttempt = 0;
    if (recoverTimer) { window.clearTimeout(recoverTimer); recoverTimer = 0; }
    clearGrace();
    if (recoverAbort) {
      try { recoverAbort.abort(); } catch (error) { /* 已结束 */ }
      recoverAbort = null;
    }
    window.__liveRecovery = {
      state: 'recovered', method, attempts, at: Date.now(),
    };
    markWhipLive(pc, { liveBadge: opts.liveBadge, okToast: '推流已自动恢复' });
  }

  function failRecovery() {
    const attempts = recoverAttempts;
    const pcState = pc.connectionState;
    recovering = false;
    recoverAttempts = 0;
    state.liveWhipRecoverAttempt = 0;
    if (recoverTimer) { window.clearTimeout(recoverTimer); recoverTimer = 0; }
    clearGrace();
    if (recoverAbort) {
      try { recoverAbort.abort(); } catch (error) { /* 已结束 */ }
      recoverAbort = null;
    }
    window.__liveRecovery = {
      state: 'failed', attempts, pcState, at: Date.now(),
    };
    failCameraPublish(mode, '推流已断开，请重新点击开播', {
      badgeText: '推流已断开 · 请重新开播',
      placeholderText: mode === 'screen'
        ? '推流已断开，请重新点击「屏幕共享开播」'
        : '推流已断开，请重新点击「摄像头开播」',
    });
  }

  function waitPcConnected(target, timeoutMs) {
    if (target.connectionState === 'connected') return Promise.resolve(true);
    return new Promise((resolve) => {
      let timer = 0;
      let done = false;
      const finish = (ok) => {
        if (done) return;
        done = true;
        window.clearTimeout(timer);
        target.removeEventListener('connectionstatechange', check);
        resolve(ok);
      };
      const check = () => {
        if (target.connectionState === 'connected') finish(true);
        else if (target.connectionState === 'failed'
          || target.connectionState === 'closed') finish(false);
      };
      target.addEventListener('connectionstatechange', check);
      timer = window.setTimeout(
        () => finish(target.connectionState === 'connected'), timeoutMs);
      check();
    });
  }

  /* 重新协商：createOffer（ICE restart 时带 iceRestart）→ 等候选收集 → POST
     同一 WHIP URL → setRemoteDescription。MediaMTX 实测同 publisher 的第二次
     POST 返回 201 并给出新 answer（不需要 overridePublisher=yes），因此这是
     首选恢复手段；失败才重建 PC。 */
  async function repostWhipOffer(target, iceRestart) {
    const offer = await target.createOffer(iceRestart ? { iceRestart: true } : undefined);
    await target.setLocalDescription(offer);
    await waitIceGathering(target, 3000);
    if (!publishActive()) return { ok: false, reason: 'cancelled' };
    const ctrl = new AbortController();
    recoverAbort = ctrl;
    const timer = window.setTimeout(() => {
      try { ctrl.abort(); } catch (error) { /* 已中止 */ }
    }, 5000);
    try {
      const resp = await fetch(liveWhipUrl(), {
        method: 'POST',
        headers: { 'Content-Type': 'application/sdp' },
        body: target.localDescription ? target.localDescription.sdp : offer.sdp,
        signal: ctrl.signal,
      });
      if (!resp.ok) return { ok: false, reason: `WHIP ${resp.status}` };
      const answer = await resp.text();
      if (!answer || answer.indexOf('v=0') < 0) {
        return { ok: false, reason: 'WHIP 未返回有效 answer' };
      }
      await target.setRemoteDescription({ type: 'answer', sdp: answer });
      return { ok: true };
    } catch (error) {
      const reason = error && error.name === 'AbortError'
        ? 'WHIP 请求超时'
        : (error && error.message ? error.message : 'WHIP 请求失败');
      return { ok: false, reason };
    } finally {
      window.clearTimeout(timer);
      if (recoverAbort === ctrl) recoverAbort = null;
    }
  }

  async function iceRestartOnce() {
    // 测试钩子 __forcePcFail 会标记 __h42SkipIceRestart：底层 PC 已被关闭，
    // 再 restartIce 没有意义，直接走重建。
    if (pc.__h42SkipIceRestart) return { ok: false, reason: 'skip-ice-restart' };
    if (typeof pc.restartIce !== 'function') {
      return { ok: false, reason: '浏览器不支持 restartIce' };
    }
    if (pc.signalingState === 'closed') return { ok: false, reason: 'pc closed' };
    pc.restartIce();
    const res = await repostWhipOffer(pc, true);
    if (!res.ok) return res;
    return { ok: await waitPcConnected(pc, RECOVER_CONNECT_TIMEOUT_MS) };
  }

  async function rebuildOnce() {
    const oldPc = pc;
    const npc = new RTCPeerConnection({ iceServers: [] });
    configureWhipPublisher(npc, stream, mode);
    pc = npc;
    if (state.liveCamera && state.liveCamera.pc === oldPc) state.liveCamera.pc = npc;
    bindConnectionState(npc);
    // 旧 PC 先断开再重建：MediaMTX 的 path 需要释放旧 publisher，否则
    // overridePublisher=no 会拒绝新 POST；实测 close 后新 POST 201（129ms）。
    try { oldPc.close(); } catch (error) { /* 已关闭 */ }
    const res = await repostWhipOffer(npc, false);
    if (!res.ok) {
      try { npc.close(); } catch (error) { /* 已关闭 */ }
      return res;
    }
    return { ok: await waitPcConnected(npc, RECOVER_CONNECT_TIMEOUT_MS) };
  }

  function scheduleRecovery() {
    if (!publishActive() || !recovering) return;
    if (recoverAttempts >= RECOVER_MAX_ATTEMPTS) { failRecovery(); return; }
    const delay = RECOVER_BACKOFF_MS[
      Math.min(recoverAttempts, RECOVER_BACKOFF_MS.length - 1)];
    state.liveWhipRecoverAttempt = recoverAttempts + 1;
    setBadgeText(`推流中断，正在恢复…（${recoverAttempts + 1}/${RECOVER_MAX_ATTEMPTS}）`);
    recoverTimer = window.setTimeout(() => {
      recoverTimer = 0;
      runRecoveryAttempt();
    }, delay);
  }

  async function runRecoveryAttempt() {
    if (!publishActive() || !recovering) return;
    recoverAttempts += 1;
    state.liveWhipRecoverAttempt = recoverAttempts;
    setBadgeText(`推流中断，正在恢复…（${recoverAttempts}/${RECOVER_MAX_ATTEMPTS}）`);
    try {
      let res = await iceRestartOnce();
      if (res.ok) { finishRecovery('ice-restart'); return; }
      if (!publishActive() || !recovering) return;
      res = await rebuildOnce();
      if (res.ok) { finishRecovery('rebuild'); return; }
    } catch (error) {
      // createOffer/setLocalDescription 在异常 PC 上可能抛错；按本次失败继续退避。
      if (!publishActive() || !recovering) return;
    }
    if (!publishActive() || !recovering) return;
    if (recoverAttempts >= RECOVER_MAX_ATTEMPTS) { failRecovery(); return; }
    scheduleRecovery();
  }

  function triggerRecovery(reason) {
    if (!publishActive() || recovering) return;
    if (!settled) return;  // 初次握手未完成，交给 10s 超时
    recovering = true;
    recoverAttempts = 0;
    state.liveWhipRecoverAttempt = 1;
    state.livePublishState = 'recovering';
    clearGrace();
    window.__liveRecovery = {
      state: 'recovering', reason, attempts: 0,
      pcState: pc.connectionState, at: Date.now(),
    };
    toast('推流中断，正在自动恢复…', 'err');
    scheduleRecovery();
  }

  function startHeartbeat() {
    if (heartbeatTimer) return;
    heartbeatTimer = window.setInterval(() => {
      if (!state.liveCamera || state.liveCamera.pc !== pc) {
        window.clearInterval(heartbeatTimer);
        heartbeatTimer = 0;
        return;
      }
      if (!settled) return;
      if (state.livePublishState === 'live' && pc.connectionState !== 'connected') {
        // 事件丢失兜底：每 10s 主动核对一次，非 connected 立即走同一恢复路径。
        triggerRecovery('heartbeat:' + pc.connectionState);
      }
    }, PUBLISH_HEARTBEAT_MS);
  }

  function onConnectionState(target) {
    if (target !== pc) return;
    if (!state.liveCamera || state.liveCamera.pc !== target) return;
    const now = target.connectionState;
    if (now === 'connected') {
      clearGrace();
      if (!settled) {
        finishSettled(true);
        markWhipLive(target, opts);
        startHeartbeat();
      } else if (recovering) {
        finishRecovery('event');
      } else if (state.livePublishState !== 'live') {
        markWhipLive(target, { liveBadge: opts.liveBadge, okToast: '推流已自动恢复' });
      }
      return;
    }
    if (now === 'failed' || now === 'closed') {
      if (!settled) { failOnce(); return; }
      if (recovering) return;
      triggerRecovery(
        now === 'failed' ? 'connectionstate-failed' : 'connectionstate-closed');
      return;
    }
    if (now === 'disconnected') {
      if (!settled || recovering) return;
      // 3s 宽限：ICE 抖动常自愈，期间回到 connected 则什么都不做。
      if (graceTimer) { window.clearTimeout(graceTimer); graceTimer = 0; }
      if (state.livePublishState === 'live') setBadgeText('推流中断，等待恢复…');
      graceTimer = window.setTimeout(() => {
        graceTimer = 0;
        if (target !== pc || !state.liveCamera || state.liveCamera.pc !== target) return;
        if (target.connectionState === 'connected') return;
        if (state.livePublishState === 'live') triggerRecovery('disconnected-grace');
      }, RECOVER_GRACE_MS);
    }
  }

  function bindConnectionState(target) {
    target.addEventListener('connectionstatechange', () => onConnectionState(target));
  }

  bindConnectionState(pc);
  state.liveWhipTimer = window.setTimeout(failOnce, WHIP_CONNECT_TIMEOUT_MS);
  try {
    const offer = await pc.createOffer();
    await pc.setLocalDescription(offer);
    await waitIceGathering(pc, 3000);
    if (settled) return state.livePublishState === 'live';
    const resp = await fetch(liveWhipUrl(), {
      method: 'POST',
      headers: { 'Content-Type': 'application/sdp' },
      body: pc.localDescription ? pc.localDescription.sdp : offer.sdp,
      signal: controller.signal,
    });
    if (!resp.ok) throw new Error(`WHIP ${resp.status}`);
    const answer = await resp.text();
    if (!answer || answer.indexOf('v=0') < 0) throw new Error('WHIP 未返回有效 answer');
    await pc.setRemoteDescription({ type: 'answer', sdp: answer });
    if (settled) return state.livePublishState === 'live';
    if (pc.connectionState === 'connected') {
      finishSettled(true);
      markWhipLive(pc, opts);
      startHeartbeat();
    }
    await settledPromise;
    return state.livePublishState === 'live'
      && Boolean(state.liveCamera) && state.liveCamera.pc === pc;
  } catch (error) {
    if (!settled) {
      finishSettled(false);
      failCameraPublish(mode, livePublishFailureToast(mode));
    }
    return false;
  }
}

/* F22：两个入口共用「停旧流 → 拿流 → 推流」。拿流失败按错误类型提示，
   推流失败由 startWhipPublish 收尾。 */
async function beginPublish(mode) {
  const isScreen = mode === 'screen';
  // H11：推流必须绑定自己的房间。按钮只给主播渲染，但路由切换后残留的
  // 推流会话可能被复用，这里做最后一道校验：房间在直播中、我是主播、
  // 且当前房间 host 就是我，三者缺一不启动。
  const myId = Number(AUTH.user && AUTH.user.id) || 0;
  const routeId = Number(state.route && state.route.id) || 0;
  // H21 校验兜底：state.liveHostId 在 render 重置窗口内可能为 0（路由刚切、
  // 页面还没渲染完），此时按当前路由重新拉一次房间确认 host，避免把主播
  // 误判成「不是主播」而拒绝推流（用户实测：屏幕共享已启动但页面说未开启）。
  let hostId = Number(state.liveHostId) || 0;
  if (myId && !hostId && routeId) {
    try {
      const room = await api(`/api/live/${routeId}`);
      hostId = Number(room && room.host_id) || 0;
      state.liveHostId = hostId;
      state.liveIsHost = hostId === myId;
      state.liveActive = room && room.status === 'live';
    } catch (error) {
      /* 拉取失败走下面的统一提示 */
    }
  }
  if (!state.liveActive || !state.liveIsHost || !myId || hostId !== myId) {
    console.warn('[publish-blocked]', {
      liveActive: state.liveActive, liveIsHost: state.liveIsHost,
      liveHostId: hostId, myId, routeId, route: state.route,
    });
    const why = !myId ? '请先登录'
      : (!state.liveActive ? '直播已结束'
        : (!state.liveIsHost ? '你不是本场主播' : '房间信息未就绪，请稍后重试'));
    toast(`无法推流：${why}`, 'err');
    return false;
  }
  // G0：自动采集与手动重试共用同一入口，livePublishing 保证同一时刻只有一条
  // getUserMedia/WHIP 流程（自动流程启动前也会检查它）。
  if (state.livePublishing) return false;
  state.livePublishing = true;
  try {
    const badge = $('#liveState');
    const restoreText = badge ? badge.textContent : '';
    const restoreClass = badge ? badge.className : '';
    stopCameraPublish();
    stopLiveHls();
    setPublishButtonsBusy(mode);
    if (badge) {
      badge.textContent = isScreen ? '等待选择共享画面…' : '摄像头连接中…';
      badge.className = 'live-state';
    }
    let stream;
    try {
      stream = isScreen ? await acquireDisplayStream() : await acquireCameraStream();
    } catch (error) {
      if (badge) { badge.textContent = restoreText; badge.className = restoreClass; }
      toast(isScreen ? screenErrorMessage(error) : cameraErrorMessage(error), 'err');
      return false;
    }
    return await startWhipPublish(stream, {
      mode,
      restoreText,
      restoreClass,
      liveBadge: isScreen ? 'LIVE · 屏幕共享推流中（WHIP）' : 'LIVE · 摄像头推流中（WHIP）',
      okToast: isScreen ? '屏幕共享推流已开始' : '摄像头推流已开始',
    });
  } finally {
    state.livePublishing = false;
    updatePublishButtons();
  }
}

/* 开播：**不请求摄像头**（2026-12-03 用户明确要求，优先级高于旧 H4 行为）。
   点「开始直播」只 POST 建房并进直播间，全程不调用 getUserMedia、不弹权限；
   进房后显示「摄像头未开启」，由主播手动点「摄像头开播 / 屏幕共享开播」才采集
   并 WHIP 推流（见 beginPublish）。建房失败时留在开播页可重试。 */
async function startLiveFlow(title) {
  let data;
  try {
    data = await api('/api/live/rooms', {
      method: 'POST',
      body: JSON.stringify({ title }),
    });
  } catch (error) {
    toast('开播失败：' + error.message, 'err');
    return false;
  }
  const id = Number(data && data.session && data.session.id) || 0;
  if (!id) {
    toast('开播失败：房间信息缺失', 'err');
    return false;
  }
  toast('已开播', 'ok');
  location.hash = `#/live/${id}`;
  return true;
}

async function startCameraPublish(roomId) {
  return beginPublish('camera');
}

async function startScreenPublish(roomId) {
  return beginPublish('screen');
}

/* 停止 WHIP 会话并释放摄像头；主播侧 badge 回到「等待主播画面」。 */
function stopCameraPublish() {
  const cancel = state.liveWhipCancel;
  state.liveWhipCancel = null;
  if (cancel) cancel();
  clearWhipTimer();
  state.livePublishState = 'idle';
  window.__h11PublishMode = '';
  const current = state.liveCamera;
  state.liveCamera = null;
  const video = $('#livePlayer');
  if (video) {
    video.dataset.cameraActive = '0';
    if (!state.liveHlsRequested) video.srcObject = null;
  }
  if (current) {
    try { current.pc.close(); } catch (error) { /* 关闭失败不影响页面 */ }
    stopStreamTracks(current.stream);
  }
  const badge = $('#liveState');
  if (badge && (state.liveIsHost || !state.liveHlsRequested)) {
    badge.textContent = '等待主播画面';
    badge.className = 'live-state';
  }
  const placeholder = $('#livePlaceholder');
  if (placeholder && !state.liveHlsRequested) {
    placeholder.hidden = false;
    const text = $('#livePlaceholderText');
    if (text) {
      text.textContent = state.liveIsHost
        ? '摄像头未开启（点上方「摄像头开播」）'
        : '主播还未开启画面';
    }
  }
}

/* U13：HLS 播放。hls.js 按需注入（不改 index.html）；没有真实流时（脚本 404 /
   浏览器无 MSE / manifest 或分片 fatal）显示「暂无画面」，不再回退占位 mp4。
   注意 hls.js 走 MSE 时 video.src 会被替换成 blob:，播放列表另存 data-hls-src。 */
function loadHlsScript() {
  if (window.Hls) return Promise.resolve(window.Hls);
  if (state.liveHlsLoader) return state.liveHlsLoader;
  state.liveHlsLoader = new Promise((resolve, reject) => {
    const script = document.createElement('script');
    script.src = '/static/vendor/hls.min.js';
    script.async = true;
    script.onload = () => {
      if (window.Hls) {
        resolve(window.Hls);
        return;
      }
      state.liveHlsLoader = null;
      reject(new Error('hls.js 未导出 Hls'));
    };
    script.onerror = () => {
      state.liveHlsLoader = null;
      reject(new Error('hls.js 静态资源加载失败'));
    };
    document.head.appendChild(script);
  });
  return state.liveHlsLoader;
}

/* G0：HLS 拿不到真实流时不再回填占位 mp4，改为页面内「暂无画面」提示，
   避免黑屏或让人误以为在播占位演示。 */
function showLiveNoPicture(message) {
  const video = $('#livePlayer');
  if (state.liveHlsPlayer) {
    try { state.liveHlsPlayer.destroy(); } catch (error) { /* 销毁失败不影响提示 */ }
    state.liveHlsPlayer = null;
  }
  if (video) {
    video.dataset.hlsActive = '0';
    video.srcObject = null;
    video.removeAttribute('src');
  }
  const placeholder = $('#livePlaceholder');
  if (placeholder) placeholder.hidden = false;
  const autoWaiting = !state.liveHlsExplicit;
  const text = $('#livePlaceholderText');
  if (text) {
    text.textContent = autoWaiting
      ? (state.liveIsHost
        ? '摄像头未开启（点上方「摄像头开播」）'
        : '主播还未开启画面')
      : '暂无画面';
  }
  const badge = $('#liveState');
  if (badge) badge.textContent = state.liveActive ? '等待主播画面' : '直播已结束';
  const note = $('#liveHlsNote');
  if (note) {
    note.hidden = false;
    note.textContent = autoWaiting
      ? '正在等待主播画面…'
      : `HLS 播放不可用：${message}；暂无画面。`;
  }
}

async function startLiveHls() {
  const video = $('#livePlayer');
  if (!video || !state.liveHlsRequested) return;
  // U16：state.liveHlsUrl 由 liveRoomPage 从 ?hls_url= 解析；U25 无自定义地址时
  // 先播 MediaMTX 落盘的摄像头 HLS，失败再回退旧本地切片（data-hls-fallback）。
  const src = state.liveHlsUrl || video.dataset.hlsSrc || asset(cameraHlsSrc());
  try {
    const Hls = await loadHlsScript();
    if (!state.liveHlsRequested || !document.contains(video)) return;
    if (!Hls.isSupported()) {
      showLiveNoPicture('当前浏览器不支持 MSE');
      return;
    }
    // 2026-12-03：hls.js 用默认配置（用户拍板「按默认来」）。不再自定义
    // lowLatencyMode / liveSyncDurationCount / maxLiveSyncPlaybackRate，
    // 避免 LL-HLS 花活带来的抖动；直播延迟由 MediaMTX 分段时长决定。
    const useLowLatency = Boolean(state.liveHlsUrl);
    // 直播缓冲调优：默认 maxBufferLength=30s 会让延迟很大且切 tab 回来落后；
    // 收紧到 6s、不回看（backBufferLength=0）、落后时 1.5x 追帧，并开启 LL 模式贴 part 边缘。
    const hlsConfig = {
      lowLatencyMode: true,
      liveSyncDurationCount: 2,
      maxBufferLength: 6,
      maxMaxBufferLength: 10,
      backBufferLength: 0,
      maxLiveSyncPlaybackRate: 1.5,
      liveDurationInfinity: true,
    };
    const begin = (source, allowFallback) => {
      const hls = new Hls(hlsConfig);
      video.dataset.hlsLatencyMode = 'default';
      state.liveHlsPlayer = hls;
      video.dataset.hlsActive = '1';
      hls.on(Hls.Events.MANIFEST_PARSED, () => {
        const placeholder = $('#livePlaceholder');
        if (placeholder) placeholder.hidden = true;
        const badge = $('#liveState');
        if (badge && state.liveActive) badge.textContent = 'LIVE · 主播画面（HLS）';
        video.play().catch(() => {});
      });
      hls.on(Hls.Events.ERROR, (event, data) => {
        if (!data || !data.fatal) return;
        const fallback = video.dataset.hlsFallback || '';
        if (allowFallback && fallback && video.dataset.hlsFallbackActive !== '1') {
          video.dataset.hlsFallbackActive = '1';
          try { hls.destroy(); } catch (error) { /* 已销毁 */ }
          if (state.liveHlsPlayer === hls) state.liveHlsPlayer = null;
          const note = $('#liveHlsNote');
          if (note) note.textContent = '摄像头 HLS 未就绪，已回退本地演示切片。';
          window.setTimeout(() => begin(fallback, false), 40);
          return;
        }
        showLiveNoPicture(data.details || data.type || '未知错误');
        // G0b: viewers retry every 2s while the room is still live.
        if (state.liveActive && !state.liveIsHost && !state.liveHlsRetryTimer) {
          state.liveHlsRetryTimer = window.setTimeout(() => {
            state.liveHlsRetryTimer = 0;
            if (!state.liveActive || state.liveIsHost) return;
            try { if (state.liveHlsPlayer) state.liveHlsPlayer.destroy(); } catch (error) { /* destroyed */ }
            state.liveHlsPlayer = null;
            startLiveHls();
          }, 2000);
        }
      });
      hls.loadSource(source);
      hls.attachMedia(video);
      // 页面不可见（切 tab/最小化）时浏览器暂停 <video>，但 hls.js 仍按缓冲拉分片
      // → 回来时 currentTime 落后几分钟（用户实测「延迟非常高」）。不可见时 stopLoad
      // 省流；恢复时 startLoad 并跳到 live edge。
      if (state.liveHlsVisibilityHandler) {
        document.removeEventListener('visibilitychange', state.liveHlsVisibilityHandler);
      }
      state.liveHlsVisibilityHandler = () => {
        if (state.liveHlsPlayer !== hls) return;
        if (document.visibilityState === 'visible') {
          try { hls.startLoad(); } catch (error) { /* 已销毁 */ }
          const edge = Number(hls.liveSyncPosition) || 0;
          if (edge > 0 && Math.abs(video.currentTime - edge) > 3) {
            try { video.currentTime = edge; } catch (error) { /* seek 失败忽略 */ }
          }
          video.play().catch(() => {});
        } else {
          try { hls.stopLoad(); } catch (error) { /* 已销毁 */ }
        }
      };
      document.addEventListener('visibilitychange', state.liveHlsVisibilityHandler);
    };
    begin(src, !state.liveHlsUrl);
  } catch (error) {
    showLiveNoPicture(error.message || 'hls.js 加载失败');
  }
}

/* ---------------- H33：观众端 WHEP（WebRTC 低延迟） ---------------- */
/* 链路：浏览器 RTCPeerConnection(recvonly video) → POST 同源 /whep/<path>/whep
   （公网 https 由 TLS 反代分流到 MediaMTX 8889；本地可用 ?whep_url= 直连）→
   MediaMTX 回 answer → 收 RTP 播放。WHEP 不是 trickle 协议：必须等 ICE 收集
   完成（最多 WHEP_ICE_TIMEOUT_MS）再 POST offer，否则 MediaMTX 会 400。
   超时 WHEP_CONNECT_TIMEOUT_MS 或 connectionState=failed/disconnected 时销毁
   pc 并回退 startLiveHls()；验收钩子 window.__whepState 记录
   {state:'connecting'|'connected'|'failed', pcState, ms, url, reason}。 */
const WHEP_ICE_TIMEOUT_MS = 3000;
const WHEP_CONNECT_TIMEOUT_MS = 8000;

/* 默认 WHEP 地址：公网 https 页面走同源 /whep 反代；本地 http 页面（30080）
   没有 /whep 路由（server/** 只读，属基础设施限制），默认返回空让观众走 HLS。
   本地要验 WHEP 用 ?whep_url= 覆盖（相对路径或 http://127.0.0.1:8889/...）。 */
function defaultWhepUrl() {
  const { protocol, hostname, origin } = window.location;
  const isLocal = hostname === 'localhost' || hostname === '127.0.0.1';
  if (protocol === 'https:' && !isLocal) return origin + '/whep/live/demo/whep';
  return '';
}

/* ?whep_url= 可写绝对地址（跨域，MediaMTX 已开 CORS）或同源相对路径。
   为空时回退 defaultWhepUrl()，并在 window.__whepUrl 暴露最终地址供验收。 */
function liveWhepUrl() {
  const raw = (state.route && state.route.query && state.route.query.get('whep_url')) || '';
  let url = '';
  if (raw) {
    if (/^https?:\/\//i.test(raw)) url = raw;
    else if (raw.startsWith('/')) url = window.location.origin + raw;
  } else {
    url = defaultWhepUrl();
  }
  window.__whepUrl = url;
  return url;
}

function whepSetState(name, extra) {
  const pc = state.liveWhepPc;
  const snapshot = {
    state: name,
    pcState: pc ? pc.connectionState : 'closed',
    ms: state.liveWhepStartedAt
      ? Math.round(performance.now() - state.liveWhepStartedAt) : 0,
    url: state.liveWhepUrl || '',
  };
  window.__whepState = Object.assign(snapshot, extra || {});
  return window.__whepState;
}

/* 连接成功后的 UI：隐藏占位、角标改 WHEP、说明改数据源。 */
function markWhepLive() {
  const video = $('#livePlayer');
  if (video) {
    video.dataset.whepActive = '1';
    video.muted = true;
    video.play().catch(() => {});
  }
  const placeholder = $('#livePlaceholder');
  if (placeholder) placeholder.hidden = true;
  const badge = $('#liveState');
  if (badge && state.liveActive) {
    badge.textContent = 'LIVE · 主播画面（WHEP）';
    badge.className = 'live-state';
  }
  const note = $('#liveHlsNote');
  if (note) note.textContent = '数据源：WebRTC（WHEP）低延迟直连；不可用时自动回退 HLS。';
}

/* 从 WHEP 地址推导回退用的 HLS 源（MediaMTX 同机 8889→8888，同源反代→/hls/）。
   推流 path 两边一致，避免回退后播到别的演示流；不是 /whep/<path>/whep 形状
   或 host 无法映射时返回空串，由调用方退回页面 data-hls-src。 */
function whepFallbackHlsSrc(whepUrl) {
  let parsed;
  try { parsed = new URL(whepUrl); } catch (error) { return ''; }
  const match = /^\/whep\/(.+)\/whep$/.exec(parsed.pathname);
  if (!match) return '';
  const path = match[1];
  if (parsed.origin === window.location.origin) return `/hls/${path}/index.m3u8`;
  if (parsed.port === '8889') return `${parsed.protocol}//${parsed.hostname}:8888/${path}/index.m3u8`;
  return '';
}

/* WHEP 失败收尾：先记 __whepState=failed，再销毁会话；只有人还在这个直播间
   才回退 HLS（离开/结束/主播自己都不回退，避免误拉流）。 */
function whepFallback(reason) {
  const detail = {
    state: 'failed',
    pcState: state.liveWhepPc ? state.liveWhepPc.connectionState : 'closed',
    ms: state.liveWhepStartedAt
      ? Math.round(performance.now() - state.liveWhepStartedAt) : 0,
    url: state.liveWhepUrl || '',
    reason: String(reason || ''),
  };
  const stillHere = Boolean(state.liveWhepRequested && state.liveActive && !state.liveIsHost);
  stopLiveWhep();
  window.__whepState = detail;
  if (!stillHere) return;
  const video = $('#livePlayer');
  const note = $('#liveHlsNote');
  if (note) note.textContent = `WHEP 不可用（${detail.reason || detail.state}），已自动回退 HLS。`;
  if (video) video.dataset.whepFallback = '1';  // 验收钩子：证明走了回退分支
  // 回退源优先用 WHEP 同 path 的 HLS（live/demo 或 live/whep），失败再退回
  // 页面默认 data-hls-src；显式来源时 HLS 失败显示「暂无画面」而不是假等待。
  const fallbackSrc = whepFallbackHlsSrc(detail.url);
  window.__whepFallbackSrc = fallbackSrc;  // 验收钩子：回退实际使用的 HLS 源
  if (fallbackSrc) {
    state.liveHlsUrl = fallbackSrc;
    state.liveHlsExplicit = true;
  }
  state.liveHlsRequested = true;
  startLiveHls();
}

async function startLiveWhep() {
  const video = $('#livePlayer');
  if (!video || !state.liveWhepRequested) return false;
  const url = state.liveWhepUrl || liveWhepUrl();
  if (!url) return false;
  // 单飞：重复 render / 重复点击不叠加连接；stopLiveWhep 会清 requested，这里
  // 先存 url，销毁旧会话后再恢复标记。
  stopLiveWhep();
  state.liveWhepRequested = true;
  state.liveWhepUrl = url;
  state.liveWhepStartedAt = performance.now();
  state.liveWhepStream = null;
  if (typeof RTCPeerConnection !== 'function') {
    whepSetState('failed', { reason: '浏览器不支持 RTCPeerConnection' });
    whepFallback('浏览器不支持 RTCPeerConnection');
    return false;
  }
  const pc = new RTCPeerConnection({ iceServers: [] });
  state.liveWhepPc = pc;
  whepSetState('connecting');
  let settled = false;
  const finish = (ok, reason) => {
    if (settled) return false;
    settled = true;
    if (state.liveWhepTimer) {
      window.clearTimeout(state.liveWhepTimer);
      state.liveWhepTimer = 0;
    }
    if (!ok) whepFallback(reason);
    return true;
  };
  // 8s 内必须 connected（ICE + 信令 + DTLS）；超时销毁并回退 HLS。
  state.liveWhepTimer = window.setTimeout(
    () => finish(false, `连接超时 ${WHEP_CONNECT_TIMEOUT_MS / 1000}s`),
    WHEP_CONNECT_TIMEOUT_MS);
  pc.ontrack = (event) => {
    if (settled || state.liveWhepPc !== pc) return;
    const stream = (event.streams && event.streams[0])
      ? event.streams[0] : new MediaStream([event.track]);
    state.liveWhepStream = stream;
    video.srcObject = stream;
    video.muted = true;
    video.dataset.whepActive = '1';
    video.play().catch(() => {});
  };
  pc.addEventListener('connectionstatechange', () => {
    if (settled || state.liveWhepPc !== pc) return;
    if (pc.connectionState === 'connected') {
      // 连上后必须撤掉 8s 超时，否则播放 8s 会被自己的超时计时器打断回退 HLS。
      if (state.liveWhepTimer) {
        window.clearTimeout(state.liveWhepTimer);
        state.liveWhepTimer = 0;
      }
      whepSetState('connected');
      markWhepLive();
    } else if (pc.connectionState === 'failed' || pc.connectionState === 'disconnected') {
      finish(false, `ICE ${pc.connectionState}`);
    }
  });
  // 可见性：WHEP 由浏览器自己管理连接，不可见时不断开、不 stopLoad；
  // 恢复可见时若被浏览器暂停则继续播放。
  state.liveWhepVisibilityHandler = () => {
    if (state.liveWhepPc !== pc) return;
    if (document.visibilityState !== 'visible') return;
    if (video.paused) video.play().catch(() => {});
  };
  document.addEventListener('visibilitychange', state.liveWhepVisibilityHandler);
  const controller = new AbortController();
  state.liveWhepAbort = controller;
  try {
    pc.addTransceiver('video', { direction: 'recvonly' });
    const offer = await pc.createOffer();
    await pc.setLocalDescription(offer);
    await waitIceGathering(pc, WHEP_ICE_TIMEOUT_MS);
    if (settled) return state.liveWhepRequested;
    const resp = await fetch(url, {
      method: 'POST',
      headers: { 'Content-Type': 'application/sdp' },
      body: pc.localDescription ? pc.localDescription.sdp : offer.sdp,
      signal: controller.signal,
    });
    if (!resp.ok) throw new Error(`WHEP ${resp.status}`);
    const answer = await resp.text();
    if (!answer || answer.indexOf('v=0') < 0) throw new Error('WHEP 未返回有效 answer');
    await pc.setRemoteDescription({ type: 'answer', sdp: answer });
    if (settled) return state.liveWhepRequested;
    if (pc.connectionState === 'connected') {
      whepSetState('connected');
      markWhepLive();
    }
    return true;
  } catch (error) {
    if (!settled) {
      whepSetState('failed', { reason: error.message || 'WHEP 请求失败' });
      finish(false, error.message || 'WHEP 请求失败');
    }
    return false;
  } finally {
    if (state.liveWhepAbort === controller) state.liveWhepAbort = null;
  }
}

function stopLiveWhep() {
  if (state.liveWhepTimer) {
    window.clearTimeout(state.liveWhepTimer);
    state.liveWhepTimer = 0;
  }
  if (state.liveWhepAbort) {
    try { state.liveWhepAbort.abort(); } catch (error) { /* 已结束 */ }
    state.liveWhepAbort = null;
  }
  if (state.liveWhepVisibilityHandler) {
    document.removeEventListener('visibilitychange', state.liveWhepVisibilityHandler);
    state.liveWhepVisibilityHandler = null;
  }
  const pc = state.liveWhepPc;
  state.liveWhepPc = null;
  if (pc) {
    try {
      pc.ontrack = null;
      pc.close();
    } catch (error) { /* 已关闭 */ }
  }
  const stream = state.liveWhepStream;
  state.liveWhepStream = null;
  if (stream) stopStreamTracks(stream);
  const video = $('#livePlayer');
  if (video) {
    video.dataset.whepActive = '0';
    // 只清 WHEP 自己的 srcObject；主播本地预览（liveCamera.stream）不能被误清。
    if (video.srcObject === stream || (!stream && !state.liveCamera)) {
      video.srcObject = null;
    }
  }
  state.liveWhepRequested = false;
  state.liveWhepStartedAt = 0;
  state.liveWhepUrl = '';
}

function stopLiveHls() {
  if (state.liveHlsVisibilityHandler) {
    document.removeEventListener('visibilitychange', state.liveHlsVisibilityHandler);
    state.liveHlsVisibilityHandler = null;
  }
  if (state.liveHlsRetryTimer) {
    window.clearTimeout(state.liveHlsRetryTimer);
    state.liveHlsRetryTimer = 0;
  }
  if (state.liveHlsPlayer) {
    try { state.liveHlsPlayer.destroy(); } catch (error) { /* 销毁失败不阻塞导航 */ }
    state.liveHlsPlayer = null;
  }
  state.liveHlsRequested = false;
  state.liveHlsUrl = '';
  const video = $('#livePlayer');
  if (video) delete video.dataset.hlsFallbackActive;
}

function stopLiveHeartbeat() {
  if (state.liveHeartbeatTimer) {
    window.clearInterval(state.liveHeartbeatTimer);
    state.liveHeartbeatTimer = 0;
  }
}

/* H1 主播心跳：进房立即打一次，此后每 10s 一次；后端 100 分钟（6000s）无心跳
   才判为 ended。刷新/关页/断网都不结束直播，只有主播主动结束或超时才结束。
   推流中（state.liveCamera 非空）主播切到别的路由也继续贴这个房间打心跳，
   保证「切页面不停播」时房间不会因无人心跳被惰性结束。
   观众不发心跳（join 已覆盖在线统计），避免无谓写请求。 */
function startLiveHeartbeat(id) {
  stopLiveHeartbeat();
  if (!AUTH.token) return;
  const roomId = Number(id) || 0;
  const beat = () => {
    const camera = state.liveCamera;
    const target = camera && camera.sessionId
      ? Number(camera.sessionId) : roomId;
    if (!target) return;
    const inRoom = state.route && state.route.name === 'live'
      && Number(state.route.id) === target;
    if (!camera && !(inRoom && state.liveActive && state.liveIsHost)) return;
    api(`/api/live/${target}/heartbeat`, { method: 'POST' }).catch(() => {});
  };
  beat();
  state.liveHeartbeatTimer = window.setInterval(beat, 10000);
}

/* 主播切走再回直播间：WHIP 推流仍在（不因路由切换停止），把本地预览接回来，
   并恢复角标与「停止共享/停止摄像头」按钮。 */
function restoreLivePublish() {
  const current = state.liveCamera;
  if (!current) return;
  const video = $('#livePlayer');
  if (video && video.srcObject !== current.stream) {
    video.srcObject = current.stream;
    video.muted = true;
    video.dataset.cameraActive = '1';
    video.play().catch(() => {});
  }
  const placeholder = $('#livePlaceholder');
  if (placeholder) placeholder.hidden = true;
  const badge = $('#liveState');
  if (badge) {
    badge.textContent = current.mode === 'screen'
      ? 'LIVE · 屏幕共享推流中（WHIP）' : 'LIVE · 摄像头推流中（WHIP）';
    badge.className = 'live-state';
  }
  updatePublishButtons();
}

/* L3：复用 2s 弹幕轮询的同一 tick 刷新房间详情，在线数与弹幕同步更新；
   不可见 / 已离开页面 / 已结束都由调用点与守卫跳过，不额外起定时器。 */
function startLivePolling(id) {
  stopLivePolling();
  let tick = 0;
  state.liveTimer = window.setInterval(() => {
    if (document.visibilityState !== 'visible') return;
    if (!state.route || state.route.name !== 'live' || Number(state.route.id) !== id) return;
    tick += 1;
    // H37：原 3 个接口都 2s 轮询 = 1.5N req/s（100 观众 150 req/s），起播窗口
    // 与 join 写、rooms 列表抢 GMP 的 P 线程。弹幕保持 2s（实时性关键），
    // 在线列表降 10s、房间详情降 4s：每 10s 5+1+2.5=8.5 次 = 0.85 req/s（-43%）。
    api(`/api/live/${id}/messages?after_id=${state.liveLastId}&limit=50`).then((data) => {
      // P3-1：统一走 appendLiveMessages 按 id 去重，防止与本地发送的回显重复。
      appendLiveMessages(data.items || []);
    }).catch(() => {});
    if (tick % 5 === 0) {
      // L4：在线列表与 viewer_count 同源（viewers 接口同时返回两者）。
      api(`/api/live/${id}/viewers?limit=${LIVE_VIEWERS_LIMIT}`)
        .then((data) => applyLiveViewers(id, data, true))
        .catch(() => {});
    }
    if (tick % 2 === 0) {
      refreshLiveRoom(id).catch(() => {});
    }
  }, 2000);
}

/* 结束态就地收口：停轮询 + 重渲染（ended 分支不再 join、不再显示在线数）。 */
async function refreshLiveRoom(id) {
  if (state.liveRefreshing) return;
  state.liveRefreshing = true;
  try {
    const room = await api(`/api/live/${id}`);
    if (!state.route || state.route.name !== 'live' || Number(state.route.id) !== id) return;
    if (room.status !== 'live') {
      stopLivePolling();
      state.liveActive = false;
      render();
      return;
    }
    updateLiveViewerCount(id, room.viewer_count);
    // P3-2：同一条 2s tick 用后端真值校正 header 弹幕数。
    updateLiveMessageCount(room.message_count);
  } finally {
    state.liveRefreshing = false;
  }
}

function stopLivePolling() {
  if (state.liveTimer) {
    clearInterval(state.liveTimer);
    state.liveTimer = 0;
  }
}

async function messagesPage(route) {
  if (!AUTH.token) return loginPrompt('登录后查看消息');
  // F5：以 URL 为准处理私信会话，刷新/直达也能恢复；?text= 用于站内转发预填。
  const dmParam = route && route.query ? route.query.get('dm') : null;
  if (dmParam) {
    const peer = Number(dmParam) || 0;
    state.msgTab = 'dm';
    if (peer > 0 && peer !== state.dmPeer) {
      state.dmPeer = peer;
      state.dmPeerUser = null;
      state.dmMessages = [];
    }
    const draft = route.query.get('text');
    if (draft) state.dmDraft = draft;
  } else {
    state.dmPeer = 0;
    state.dmPeerUser = null;
    state.dmMessages = [];
    state.dmDraft = '';
  }
  const data = await api(`/api/notifications?limit=50`);
  state.notifications = data.items || [];
  state.notifUnread = Number(data.unread) || 0;
  updateUnreadBadge(data.unread);
  if (state.msgTab === 'dm') {
    if (state.dmPeer > 0) {
      if (!state.dmPeerUser) await loadDialog(state.dmPeer);
      return dmDialogHtml();
    }
    if (!state.conversations) await loadConversations();
    return dmListHtml();
  }
  return `<div class="page-head"><div><h1>消息</h1><p>@${esc(AUTH.user ? AUTH.user.username : 'user')} 的通知</p></div>
      <span class="count">未读 ${data.unread}</span></div>
    <div class="seg" id="msgSeg">
      <button class="active" type="button" data-action="msg-tab" data-tab="notif">通知 ${data.unread}</button>
      <button type="button" data-action="msg-tab" data-tab="dm">私信 ${state.conversationUnread || 0}</button>
      <button type="button" data-action="mark-read">全部已读</button>
    </div>
    ${state.isAdmin ? '<p style="padding:0 16px"><a class="link-btn" href="#/admin/review">进入审核后台 →</a></p>' : ''}
    <div id="notifList">${notificationItemsHtml(state.notifications)}</div>`;
}

/// P3-2：消息页驻留轮询——4s 一次（≤5s 验收），页面不可见时跳过；只刷新通知 tab。
async function refreshMessagesPage() {
  if (!AUTH.token) return false;
  if (!state.route || state.route.name !== 'messages' || state.msgTab === 'dm') return false;
  if (state.msgRefreshing) return false;
  state.msgRefreshing = true;
  try {
    const data = await api('/api/notifications?limit=50');
    // 请求期间用户可能已切走页面/切到私信 tab，过期响应必须丢弃。
    if (!state.route || state.route.name !== 'messages' || state.msgTab === 'dm') return false;
    state.notifications = data.items || [];
    state.notifUnread = Number(data.unread) || 0;
    updateUnreadBadge(state.notifUnread);
    const count = $('.page-head .count');
    if (count) count.textContent = `未读 ${state.notifUnread}`;
    const tab = document.querySelector('[data-action="msg-tab"][data-tab="notif"]');
    if (tab) tab.textContent = `通知 ${state.notifUnread}`;
    const list = $('#notifList');
    if (list) list.innerHTML = notificationItemsHtml(state.notifications);
    return true;
  } catch {
    return false;
  } finally {
    state.msgRefreshing = false;
  }
}

function startMessagesPolling() {
  stopMessagesPolling();
  state.msgTimer = window.setInterval(() => {
    if (document.visibilityState !== 'visible') return;
    refreshMessagesPage().catch(() => {});
  }, 4000);
}

function stopMessagesPolling() {
  if (state.msgTimer) {
    clearInterval(state.msgTimer);
    state.msgTimer = 0;
  }
}

async function refreshUnread() {
  if (!AUTH.token) { updateUnreadBadge(0); return; }
  try {
    const data = await api('/api/notifications?limit=1');
    updateUnreadBadge(data.unread);
  } catch {
    updateUnreadBadge(0);
  }
}

// P2-1：审核通知（review/audit/approve）与互动通知一样带 video_id，必须跳详情。
const NOTIFICATION_VIDEO_TYPES = new Set([
  'like', 'comment', 'reply', 'favorite', 'review', 'audit', 'approve',
]);

/// P3-3：按通知类型解析跳转目标；字段缺失（null）时返回空串，由调用方给 toast，禁止静默。
function notificationTarget(item) {
  if (!item) return '';
  const type = String(item.type || '');
  if (type === 'follow' || type === 'follower') {
    const actorId = Number(item.actor_id);
    return actorId > 0 ? `#/profile/${actorId}` : '';
  }
  if (NOTIFICATION_VIDEO_TYPES.has(type) || String(item.content || '').includes('通过审核')) {
    const videoId = Number(item.video_id) || 0;
    if (videoId > 0) return `#/video/${videoId}`;
    // 历史数据的 payload 可能没有 video_id：从正文「…#104」兜底解析，解析不到才判未关联。
    const match = /#(\d+)/.exec(String(item.content || ''));
    return match ? `#/video/${Number(match[1])}` : '';
  }
  return '';
}

async function markNotificationRead(trigger) {
  if (!AUTH.token) return;
  const id = trigger.dataset.id;
  // P2-1：优先用节点上的 data-* 还原目标（轮询重渲染后 state 可能已不含该条），state 仅作兜底。
  const item = state.notifications.find((entry) => Number(entry.id) === Number(id)) || {
    type: trigger.dataset.type || '',
    video_id: Number(trigger.dataset.videoId) || 0,
    actor_id: Number(trigger.dataset.actorId) || 0,
    content: '',
  };
  const href = notificationTarget(item);
  try {
    const data = await api(`/api/notifications/${id}/read`, { method: 'POST' });
    if (item) item.is_read = true;
    updateUnreadBadge(data.unread);
    const count = $('.page-head .count');
    if (count) count.textContent = `未读 ${data.unread}`;
    const tabUnread = document.querySelector('[data-action="msg-tab"][data-tab="notif"]');
    if (tabUnread) tabUnread.textContent = `通知 ${data.unread}`;
    const node = document.querySelector(`[data-action="read-notification"][data-id="${id}"]`);
    if (node) {
      node.classList.remove('unread');
      node.querySelector('.unread-dot')?.remove();
    }
    // 标记已读成功后再跳转：保留未读数同步，也避免导航打断请求。
    if (href) location.hash = href;
    else toast('该通知未关联作品', 'err');
  } catch (error) {
    toast('标记已读失败：' + error.message, 'err');
  }
}

async function markAllRead() {
  if (!AUTH.token) return;
  try {
    const data = await api('/api/notifications/read-all', { method: 'POST' });
    state.notifications.forEach((item) => { item.is_read = true; });
    updateUnreadBadge(0);
    await render();
    toast(`已全部标记已读（${data.updated} 条）`, 'ok');
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  }
}


/* ---------------- 本轮 B：私信 / 举报 / 拉黑 / 编辑删除 / 审核 ---------------- */

function dmMessagesHtml() {
  const messages = state.dmMessages || [];
  if (!messages.length) {
    return '<p class="hint" style="padding:14px 0">还没有私信，打个招呼吧。</p>';
  }
  return messages.map((message) => {
    const mine = Number(message.from_user_id) === meId();
    return `<div class="dm-bubble${mine ? ' mine' : ''}">
      <p>${esc(message.content)}</p>
      <time>${timeAgo(message.created_at)}${message.is_read || mine ? '' : ' · 未读'}</time>
    </div>`;
  }).join('');
}

function dmThreadsHtml() {
  const items = state.conversations || [];
  if (!items.length) {
    return emptyView('信', '还没有私信', '在个人主页或视频作者处点「私信」发起会话。', '');
  }
  return `<div class="dm-list">${items.map((item) => `<button class="notif dm-item" type="button"
      data-action="open-dm" data-id="${item.user_id}">
      ${avatar(item.nickname, asset(item.avatar))}
      <div class="notif-body"><p><b>${esc(item.nickname)}</b> ${esc(item.last_message)}</p>
      <time>${timeAgo(item.last_at)}</time></div>
      ${item.unread ? `<span class="unread-dot">${item.unread > 99 ? '99+' : item.unread}</span>` : ''}
    </button>`).join('')}</div>`;
}

function dmListHtml() {
  const notifUnread = Number(state.notifUnread) || 0;
  const dmUnread = Number(state.conversationUnread) || 0;
  return `<div class="page-head"><div><h1>消息</h1><p>通知与私信</p></div>
      <span class="count">私信未读 ${dmUnread}</span></div>
    <div class="seg" id="msgSeg">
      <button type="button" data-action="msg-tab" data-tab="notif">通知 ${notifUnread}</button>
      <button class="active" type="button" data-action="msg-tab" data-tab="dm">私信 ${dmUnread}</button>
    </div>
    ${state.isAdmin ? '<p style="padding:0 16px"><a class="link-btn" href="#/admin/review">进入审核后台 →</a></p>' : ''}
    <div id="dmThreads">${dmThreadsHtml()}</div>`;
}

function dmDialogHtml() {
  const peer = state.dmPeerUser || { id: state.dmPeer, nickname: '用户' };
  return `<div class="page-head"><div>
      <button class="ghost-btn" type="button" data-action="dm-back">← 返回会话</button>
      <h1>${esc(peer.nickname)}</h1><p>私信已读/新消息约 2 秒轮询同步</p>
    </div></div>
    <div class="dm-dialog" id="dmList">${dmMessagesHtml()}</div>
    <form class="comment-form" id="dmForm">
      <input id="dmInput" type="text" maxlength="500" placeholder="发私信…" autocomplete="off" value="${esc(state.dmDraft || '')}">
      <button class="primary-btn" type="submit">发送</button>
    </form>`;
}

async function loadConversations() {
  const data = await api('/api/messages/conversations?limit=50');
  state.conversations = data.items || [];
  state.conversationUnread = Number(data.unread) || 0;
}

async function loadDialog(peerId) {
  const data = await api(`/api/messages/${peerId}?limit=50`);
  state.dmPeer = Number(peerId);
  state.dmPeerUser = data.peer || state.dmPeerUser;
  state.dmMessages = data.items || [];
}

async function refreshDialogOnly() {
  if (!state.dmPeer) return;
  if (!state.route || state.route.name !== 'messages' || state.msgTab !== 'dm') return;
  // F5：会话打开即视为已读，轮询用默认 mark_read=1，避免未读数常驻。
  const data = await api(`/api/messages/${state.dmPeer}?limit=50`);
  if (!state.route || state.route.name !== 'messages' || state.msgTab !== 'dm') return;
  if (Number(state.dmPeer) !== Number(data.peer && data.peer.id)) return;
  state.dmMessages = data.items || [];
  const list = $('#dmList');
  if (list) list.innerHTML = dmMessagesHtml();
}

async function sendDm(form) {
  const input = $('#dmInput');
  const content = (input && input.value ? input.value : '').trim();
  if (!content) return;
  if (!state.dmPeer) return;
  const button = form ? form.querySelector('button[type="submit"]') : null;
  if (button) button.disabled = true;
  try {
    await api('/api/messages', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ to_user_id: state.dmPeer, content }),
    });
    if (input) input.value = '';
    state.dmDraft = '';
    await loadDialog(state.dmPeer);
    const list = $('#dmList');
    if (list) list.innerHTML = dmMessagesHtml();
    // 回会话列表时必须重新拉取，不能复用发送前的旧列表。
    state.conversations = null;
    const pageHeadCount = $('.page-head .count');
    if (pageHeadCount) pageHeadCount.textContent = '私信未读 0';
    const view = $('#view');
    if (view) view.scrollTop = view.scrollHeight;
    toast('已发送', 'ok');
  } catch (error) {
    toast('发送失败：' + error.message, 'err');
  } finally {
    if (button) button.disabled = false;
  }
}

async function refreshDmTab() {
  if (!AUTH.token || !state.route || state.route.name !== 'messages') return false;
  if (state.msgTab !== 'dm') return false;
  if (state.dmPeer > 0) {
    await refreshDialogOnly();
    return true;
  }
  await loadConversations();
  const box = $('#dmThreads');
  if (box) box.innerHTML = dmThreadsHtml();
  const count = $('.page-head .count');
  if (count) count.textContent = `私信未读 ${state.conversationUnread || 0}`;
  const tab = document.querySelector('[data-action="msg-tab"][data-tab="dm"]');
  if (tab) tab.textContent = `私信 ${state.conversationUnread || 0}`;
  return true;
}

/// F5：私信 tab 驻留轮询 2s（验收上限 5s，给无头浏览器定时器抖动留余量）。
function startDmPolling() {
  stopDmPolling();
  state.dmTimer = window.setInterval(() => {
    if (document.visibilityState !== 'visible') return;
    refreshDmTab().catch(() => { /* 轮询失败静默重试 */ });
  }, 2000);
}

function stopDmPolling() {
  if (state.dmTimer) {
    clearInterval(state.dmTimer);
    state.dmTimer = 0;
  }
}

function closeModal() {
  document.getElementById('reportModal')?.remove();
  document.getElementById('reviewRejectModal')?.remove();
  document.getElementById('liveViewersModal')?.remove();
  document.getElementById('collectionPickerModal')?.remove();
}

/* L5/F10：举报目标类型的中文名；live_message/live_session 避免后台/弹窗直出英文枚举。 */
const REPORT_TARGET_LABELS = {
  video: '视频', comment: '评论', user: '用户',
  live_message: '直播弹幕', live_session: '直播',
};

function reportTargetLabel(type) {
  return REPORT_TARGET_LABELS[type] || '内容';
}

function openReportDialog(type, id, label) {
  if (!AUTH.token) {
    // P3-1：toast 会被随后的 render()→clearToast() 清掉，把原因带到登录页展示。
    state.loginNotice = '请先登录后再举报。';
    location.hash = '#/login';
    return;
  }
  closeModal();
  const reasons = [
    ['porn', '色情低俗'], ['violence', '暴力血腥'],
    ['infringement', '侵权抄袭'], ['spam', '垃圾广告'],
  ];
  const backdrop = document.createElement('div');
  backdrop.id = 'reportModal';
  backdrop.style.cssText = 'position:fixed;inset:0;z-index:99;background:rgba(0,0,0,.65);display:flex;align-items:center;justify-content:center;padding:18px';
  backdrop.innerHTML = `<form id="reportForm" data-type="${esc(type)}" data-id="${Number(id) || 0}"
      style="width:min(420px,100%);background:#181820;border:1px solid #2e2e3a;border-radius:14px;padding:18px;color:#eee">
    <h2 style="margin:0 0 6px;font-size:17px">举报${reportTargetLabel(type)}</h2>
    <p class="hint" style="margin:0 0 12px">目标 #${Number(id) || 0}${label ? ' · ' + esc(label) : ''} · 24 小时内处理</p>
    ${reasons.map(([value, text]) => `<label style="display:flex;gap:8px;align-items:center;margin:8px 0">
      <input type="radio" name="reason" value="${value}"> ${text}</label>`).join('')}
    <label style="display:block;margin:10px 0 4px">补充说明（≤200 字）</label>
    <textarea id="reportDetail" rows="3" maxlength="200"
      style="width:100%;box-sizing:border-box;background:#101018;color:#eee;border:1px solid #333;border-radius:8px;padding:8px"></textarea>
    <div style="display:flex;gap:8px;margin-top:14px">
      <button class="primary-btn" type="submit">提交举报</button>
      <button class="ghost-btn" type="button" data-action="report-cancel">取消</button>
    </div></form>`;
  document.body.appendChild(backdrop);
  $('#reportForm').addEventListener('submit', submitReport);
}

async function submitReport(event) {
  event.preventDefault();
  const form = event.target;
  const checked = form.querySelector('input[name="reason"]:checked');
  if (!checked) {
    // P2-4：不允许静默按「垃圾广告」提交，先让用户明确选择。
    toast('请选择举报原因', 'err');
    return;
  }
  const reason = checked.value;
  const detail = ($('#reportDetail')?.value || '').trim();
  const type = form.dataset.type || 'video';
  const id = Number(form.dataset.id) || 0;
  try {
    const data = await api('/api/reports', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ target_type: type, target_id: id, reason, detail }),
    });
    closeModal();
    toast(`举报已受理，回执 ${data.receipt}（24 小时内处理）`, 'ok');
  } catch (error) {
    toast('举报失败：' + error.message, 'err');
  }
}

async function toggleBlock(userId, blocked) {
  if (!AUTH.token) {
    toast('请先登录');
    location.hash = '#/login';
    return;
  }
  try {
    await api(`/api/users/${userId}/block`, { method: blocked ? 'DELETE' : 'POST' });
    state.blockedIds = (state.blockedIds || []).filter((id) => Number(id) !== Number(userId));
    if (!blocked) state.blockedIds.push(Number(userId));
    toast(blocked ? '已取消拉黑' : '已拉黑：互不可见 / 不可评论 / 不可私信', 'ok');
    await render();
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  }
}

async function deleteVideo(id) {
  if (!window.confirm('确认删除？视频会进入回收站，7 天内可恢复。')) return;
  try {
    const data = await api(`/api/videos/${id}`, { method: 'DELETE' });
    toast(`已删除（${data.recycle_days} 天内可恢复）`, 'ok');
    location.hash = `#/profile/${meId()}`;
  } catch (error) {
    toast('删除失败：' + error.message, 'err');
  }
}

async function restoreVideo(id) {
  try {
    await api(`/api/videos/${id}/restore`, { method: 'POST' });
    toast('已从回收站恢复', 'ok');
    await render();
  } catch (error) {
    toast('恢复失败：' + error.message, 'err');
  }
}

async function saveVideoEdit(form) {
  const id = Number(form.dataset.id) || 0;
  const title = ($('#editVideoTitle')?.value || '').trim();
  const tags = ($('#editVideoTags')?.value || '')
    .split(',').map((tag) => tag.trim().replace(/^#+/, '')).filter(Boolean).slice(0, 5);
  try {
    await api(`/api/videos/${id}`, {
      method: 'PATCH',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ title, tags }),
    });
    state.editVideoId = 0;
    toast('已保存', 'ok');
    await render();
  } catch (error) {
    toast('保存失败：' + error.message, 'err');
  }
}

async function recyclePage() {
  if (!AUTH.token) return loginPrompt('登录后查看回收站');
  const data = await api('/api/users/me/recycle-bin?limit=50');
  const items = data.items || [];
  return `<div class="page-head"><div><h1>回收站</h1><p>软删视频保留 7 天</p></div>
      <span class="count">${items.length}</span></div>
    ${items.length ? `<div class="works-grid">${items.map((video) => `<div class="work">
      <img src="${esc(asset(video.cover))}" alt="${esc(video.title)}" loading="lazy" onerror="this.style.opacity=0">
      <span class="work-like">${esc(video.title)}</span>
      <button class="ghost-btn" type="button" data-action="restore-video" data-id="${video.id}">恢复</button>
    </div>`).join('')}</div>`
    : emptyView('回', '回收站为空', '删除的作品会在这里保留 7 天。', '')}`;
}

/* H40：草稿箱与 #/user/:id 兜底。草稿列表走服务端，刷新/切页不会丢；
   「继续发布」把 video_id 带进 #/publish?draft=ID，发布页再校验作者归属。 */
const DRAFT_STATUS_LABEL = { draft: '草稿', reviewing: '审核中', rejected: '未通过' };
const DRAFT_TRANSCODE_LABEL = { pending: '转码中', done: '转码完成', failed: '转码失败' };

async function userAliasPage(route) {
  const id = Number(route.id) || 0;
  if (!id) {
    return emptyView('?', '用户不存在', '链接里的用户 id 无效，请检查后重试。',
      '<a class="primary-btn" href="#/feed">回首页</a>');
  }
  try {
    const user = await api(`/api/users/${id}`);
    location.replace(`#/profile/${Number(user.id) || id}`);
    return loadingView({ name: 'profile' });
  } catch (error) {
    if (error && Number(error.status) === 404) {
      return emptyView('?', '用户不存在', '该用户可能已注销，或链接有误。',
        '<a class="primary-btn" href="#/feed">回首页</a><a class="ghost-btn" href="#/search">去搜索</a>');
    }
    throw error;
  }
}

async function draftsPage() {
  if (!AUTH.token) return loginPrompt('登录后查看草稿箱');
  const data = await api('/api/users/me/drafts?limit=50');
  const items = data.items || [];
  const cards = items.map((video) => {
    const status = DRAFT_STATUS_LABEL[video.status] || video.status || '草稿';
    const transcode = DRAFT_TRANSCODE_LABEL[video.transcode_status]
      || video.transcode_status || '待转码';
    const failed = video.transcode_status === 'failed';
    const canContinue = video.status === 'draft' || video.status === 'reviewing';
    return `<article style="${panelStyle()};display:flex;gap:12px;align-items:flex-start">
      <a href="#/video/${video.id}" style="flex:0 0 120px">
        <img src="${esc(asset(video.cover))}" alt="${esc(video.title)}" loading="lazy"
          style="width:120px;aspect-ratio:16/9;object-fit:cover;border-radius:8px" onerror="this.style.opacity=0">
      </a>
      <div style="flex:1;min-width:0">
        <h3 style="margin:0 0 6px;font-size:15px"><a href="#/video/${video.id}">${esc(video.title)}</a></h3>
        <p class="hint" style="margin:0 0 6px">状态：${esc(status)} · ${esc(transcode)} · ${fmtDuration(video.duration_ms)}</p>
        ${failed && video.transcode_error ? `<p class="hint" style="color:#f55;margin:0 0 6px">失败原因：${esc(video.transcode_error)}</p>` : ''}
        <div class="form-actions" style="margin:8px 0 0">
          ${canContinue ? `<button class="primary-btn" type="button" data-action="continue-draft" data-id="${video.id}">继续发布</button>` : ''}
          <button class="ghost-btn" type="button" data-action="delete-draft" data-id="${video.id}">删除</button>
        </div>
      </div>
    </article>`;
  }).join('');
  return `${pageHead('草稿箱', '未发布的视频（草稿/审核中/未通过）；刷新或切页后可在这里找回')}
    <p class="hint">共 ${items.length} 条；点「继续发布」跳到发布页并保留草稿 id。</p>
    ${items.length ? `<div style="display:grid;gap:10px">${cards}</div>`
      : emptyView('稿', '草稿箱为空', '上传视频并保存草稿后，会出现在这里。',
        '<a class="primary-btn" href="#/publish">去发布</a>')}`;
}

async function deleteDraft(id) {
  if (!id) return;
  try {
    await api(`/api/videos/${id}`, { method: 'DELETE' });
    if (Number(state.publishVideoId) === Number(id)) state.publishVideoId = 0;
    toast('草稿已删除', 'ok');
    await render();
  } catch (error) {
    toast('删除失败：' + error.message, 'err');
  }
}

async function notifySettingsPage() {
  if (!AUTH.token) return loginPrompt('登录后查看设置');
  const [notif, teen, blocks] = await Promise.all([
    api('/api/users/me/notifications'),
    api('/api/users/me/teen-mode'),
    api('/api/users/me/blocks'),
  ]);
  state.teenMode = teen;
  const blockItems = blocks.items || [];
  return `<div class="page-head"><div><h1>设置</h1><p>免打扰 / 青少年模式 / 黑名单</p></div></div>
    <form class="edit-form" id="dndForm">
      <h2 style="font-size:16px">免打扰</h2>
      <label><input type="checkbox" id="dndEnabled" ${notif.dnd_enabled ? 'checked' : ''}> 开启免打扰</label>
      <label>开始 <input type="time" id="dndStart" value="${esc(notif.dnd_start || '22:00')}"></label>
      <label>结束 <input type="time" id="dndEnd" value="${esc(notif.dnd_end || '08:00')}"></label>
      <p class="hint">当前无推送通道：设置只存储 + 提供查询接口，接入推送后按此抑制夜间推送。</p>
      <div class="form-actions"><button class="primary-btn" type="submit">保存免打扰</button></div>
    </form>
    <form class="edit-form" id="teenForm">
      <h2 style="font-size:16px">青少年模式</h2>
      <label><input type="checkbox" id="teenEnabled" ${teen.enabled ? 'checked' : ''}> 开启青少年模式</label>
      <label>每日时长限制（分钟）<input type="number" id="teenLimit" min="0" max="180" value="${Number(teen.daily_limit_minutes) || 40}"></label>
      <p class="hint">简单版：只存储 + 内容过滤占位（开启后评论列表过滤敏感词）。</p>
      <div class="form-actions"><button class="primary-btn" type="submit">保存青少年模式</button></div>
    </form>
    <section class="edit-form">
      <h2 style="font-size:16px">黑名单（${blockItems.length}）</h2>
      ${blockItems.length ? blockItems.map((user) => `<div style="display:flex;justify-content:space-between;align-items:center;padding:6px 0">
        <span>${esc(user.nickname)}</span>
        <button class="ghost-btn" type="button" data-action="block" data-id="${user.id}" data-blocked="true">取消拉黑</button>
      </div>`).join('') : '<p class="hint">还没有拉黑任何人。</p>'}
    </section>`;
}

async function saveNotificationSettings() {
  const enabled = Boolean($('#dndEnabled')?.checked);
  const start = $('#dndStart')?.value || '22:00';
  const end = $('#dndEnd')?.value || '08:00';
  try {
    await api('/api/users/me/notifications', {
      method: 'PUT',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ dnd_enabled: enabled, dnd_start: start, dnd_end: end }),
    });
    toast('免打扰设置已保存', 'ok');
  } catch (error) {
    toast('保存失败：' + error.message, 'err');
  }
}

async function saveTeenMode() {
  const enabled = Boolean($('#teenEnabled')?.checked);
  const limitInput = $('#teenLimit');
  // 设置页只有开关，没有时长输入；沿用接口里的现值，避免把已有分钟数重置成默认值。
  const minutes = limitInput
    ? Number(limitInput.value || 40)
    : Number((state.teenMode && state.teenMode.daily_limit_minutes) || 40);
  try {
    const data = await api('/api/users/me/teen-mode', {
      method: 'PUT',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ enabled, daily_limit_minutes: minutes }),
    });
    state.teenMode = (data && data.teen_mode) || { enabled, daily_limit_minutes: minutes };
    toast(enabled ? '青少年模式已开启' : '青少年模式已关闭', 'ok');
  } catch (error) {
    const box = $('#teenEnabled');
    if (box) box.checked = Boolean(state.teenMode && state.teenMode.enabled);
    toast('保存失败：' + error.message, 'err');
  }
}

function adminQueueHtml() {
  const items = state.adminQueue || [];
  if (!items.length) {
    return emptyView('审', '队列为空', '发布待审 / 被举报的内容会进入这里。', '');
  }
  return items.map((item) => `<article class="notif" data-review-id="${item.id}">
    <div class="notif-body">
      <p><b>${item.target_type === 'video' ? '视频' : '评论'} #${item.target_id}</b>
        · ${esc(item.author || '未知作者')} · ${esc(item.reason || '待审')}</p>
      <p>${esc(item.title || item.content || '（内容已删除）')}</p>
      <time>${timeAgo(item.created_at)}</time>
      <div class="form-actions">
        <button class="primary-btn" type="button" data-action="review-approve" data-id="${item.id}">通过</button>
        <button class="ghost-btn" type="button" data-action="review-reject" data-id="${item.id}">驳回</button>
      </div>
    </div></article>`).join('');
}

function adminReportsHtml() {
  const items = state.adminReports || [];
  if (!items.length) {
    return emptyView('报', '暂无待处理举报', '用户举报会实时出现在这里。', '');
  }
  return items.map((report) => `<article class="notif" data-report-id="${report.id}">
    <div class="notif-body">
      <p><b>${esc(report.receipt || 'R-' + report.id)}</b> · ${esc(report.reason_label || report.reason)}
        · ${esc(reportTargetLabel(report.target_type))} #${report.target_id} · 举报人 ${esc(report.reporter)}</p>
      <p>${esc(report.detail || '（无补充说明）')}</p>
      <time>24h 时限：${new Date(Number(report.due_at) * 1000).toLocaleString('zh-CN')}</time>
      <div class="form-actions">
        <button class="primary-btn" type="button" data-action="handle-report" data-id="${report.id}" data-handle="remove">下架内容</button>
        <button class="ghost-btn" type="button" data-action="handle-report" data-id="${report.id}" data-handle="warn">警告</button>
        <button class="ghost-btn" type="button" data-action="handle-report" data-id="${report.id}" data-handle="dismiss">驳回举报</button>
      </div>
    </div></article>`).join('');
}

async function adminReviewPage() {
  if (!AUTH.token) return loginPrompt('登录后访问审核后台');
  const who = await api('/api/admin/whoami');
  state.isAdmin = Boolean(who.is_admin);
  if (!state.isAdmin) {
    return emptyView('审', '无权限', '当前账号没有管理员权限，请联系站点管理员。', '');
  }
  const [queue, reports, reasons] = await Promise.all([
    api('/api/admin/review/queue?status=pending&limit=50'),
    api('/api/admin/reports?status=pending&limit=50'),
    api('/api/admin/review/reasons'),
  ]);
  state.adminQueue = queue.items || [];
  state.adminReports = reports.items || [];
  state.reviewReasons = reasons.reasons || [];
  const queueCount = state.adminQueue.length;
  const reportCount = state.adminReports.length;
  return `<div class="page-head"><div><h1>审核后台</h1><p>人审队列 + 举报处理（仅管理员）</p></div>
      <span class="count">待审 ${queueCount} · 举报 ${reportCount}</span></div>
    <div class="seg">
      <button class="${state.adminTab === 'queue' ? 'active' : ''}" type="button" data-action="admin-tab" data-tab="queue">人审队列 ${queueCount}</button>
      <button class="${state.adminTab === 'reports' ? 'active' : ''}" type="button" data-action="admin-tab" data-tab="reports">举报处理 ${reportCount}</button>
    </div>
    <div id="adminBody">${state.adminTab === 'reports' ? adminReportsHtml() : adminQueueHtml()}</div>`;
}

function openReviewReject(id) {
  closeModal();
  const reasons = state.reviewReasons && state.reviewReasons.length
    ? state.reviewReasons
    : ['色情低俗', '暴力血腥', '侵权抄袭', '垃圾广告', '违法违规', '其他'];
  const backdrop = document.createElement('div');
  backdrop.id = 'reviewRejectModal';
  backdrop.style.cssText = 'position:fixed;inset:0;z-index:99;background:rgba(0,0,0,.65);display:flex;align-items:center;justify-content:center;padding:18px';
  backdrop.innerHTML = `<div style="width:min(420px,100%);background:#181820;border:1px solid #2e2e3a;border-radius:14px;padding:18px;color:#eee">
    <h2 style="margin:0 0 6px;font-size:17px">驳回审核（原因模板）</h2>
    <p class="hint" style="margin:0 0 12px">审核项 #${Number(id) || 0}</p>
    ${reasons.map((text, index) => `<label style="display:flex;gap:8px;align-items:center;margin:8px 0">
      <input type="radio" name="reviewReason" value="${esc(text)}" ${index === 0 ? 'checked' : ''}> ${esc(text)}</label>`).join('')}
    <label style="display:block;margin:10px 0 4px">补充说明（≤100 字）</label>
    <input id="reviewRejectNote" maxlength="100"
      style="width:100%;box-sizing:border-box;background:#101018;color:#eee;border:1px solid #333;border-radius:8px;padding:8px">
    <div style="display:flex;gap:8px;margin-top:14px">
      <button class="primary-btn" type="button" data-action="review-reject-submit" data-id="${Number(id) || 0}">确认驳回</button>
      <button class="ghost-btn" type="button" data-action="report-cancel">取消</button>
    </div></div>`;
  document.body.appendChild(backdrop);
}

async function submitReviewReject(id) {
  const selected = document.querySelector('#reviewRejectModal input[name="reviewReason"]:checked');
  const note = ($('#reviewRejectNote')?.value || '').trim();
  const reason = [selected ? selected.value : '其他', note].filter(Boolean).join('：');
  try {
    await api(`/api/admin/review/${id}/reject`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ reason }),
    });
    state.adminQueue = (state.adminQueue || []).filter((item) => Number(item.id) !== Number(id));
    closeModal();
    toast('已驳回并通知作者', 'ok');
    const body = $('#adminBody');
    if (body) body.innerHTML = adminQueueHtml();
  } catch (error) {
    toast('驳回失败：' + error.message, 'err');
  }
}

async function reviewApprove(id) {
  try {
    await api(`/api/admin/review/${id}/approve`, { method: 'POST' });
    state.adminQueue = (state.adminQueue || []).filter((item) => Number(item.id) !== Number(id));
    toast('已通过', 'ok');
    const body = $('#adminBody');
    if (body) body.innerHTML = adminQueueHtml();
  } catch (error) {
    toast('操作失败：' + error.message, 'err');
  }
}

async function handleReport(id, action) {
  const report = (state.adminReports || []).find((item) => Number(item.id) === Number(id));
  const hidesLiveMessage = action === 'remove' && report && report.target_type === 'live_message';
  if (action === 'remove' && !window.confirm(hidesLiveMessage ? '确认下架并隐藏该直播弹幕？' : '确认下架该内容？')) return;
  try {
    const data = await api(`/api/admin/reports/${id}/handle`, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ action }),
    });
    state.adminReports = (state.adminReports || []).filter((item) => Number(item.id) !== Number(id));
    // L6：直播弹幕下架 = 隐藏；文案明确「已隐藏」，与视频/评论的「已处理」区分。
    toast(hidesLiveMessage && data && data.hidden
      ? '直播弹幕已隐藏，举报人回执已发送'
      : '举报已处理，已给举报人发回执', 'ok');
    const body = $('#adminBody');
    if (body) body.innerHTML = adminReportsHtml();
  } catch (error) {
    toast('处理失败：' + error.message, 'err');
  }
}

/* ---------------- 登录 / 注册 ---------------- */

/* P2-4：登录后回原页。redirect 只接受站内 hash 路由：
   拒绝 "//host"（协议相对）、反斜杠、控制字符与登录页自身，防开放重定向/循环。 */
function currentHashPath() {
  const hash = location.hash || '';
  return hash.startsWith('#/') && hash.length > 2 ? hash : '#/feed';
}

function loginRedirectHash() {
  return '#/login?redirect=' + encodeURIComponent(currentHashPath());
}

function safeRedirectTarget(raw) {
  const value = String(raw || '').trim();
  if (!value || value.length > 512) return '';
  if (!value.startsWith('#/') || value.startsWith('#//')) return '';
  if (value.includes('\\') || /[\u0000-\u001f\u007f]/.test(value)) return '';
  if (value === '#/login' || value.startsWith('#/login?')) return '';
  return value;
}

function authPage() {
  const register = state.authMode === 'register';
  // P3-1：消费一次「需要登录」的跳转提示（如举报拦截），渲染后即清，避免下次进入登录页残留。
  const loginNotice = state.loginNotice;
  state.loginNotice = '';
  return `<div class="auth-card">
    <h1>${register ? '注册抖音账号' : '登录抖音'}</h1>
    ${loginNotice ? `<div class="notice err" id="loginNotice" role="alert">${esc(loginNotice)}</div>` : ''}
    <p class="hint">${register ? '手机号（6-20 位数字）或邮箱 + 密码' : '演示账号：user01 / Passw0rd!'}</p>
    <form id="authForm">
      <label>手机号 / 邮箱<input id="authAccount" autocomplete="username" required
        placeholder="${register ? 'you@example.com 或 13800000000' : 'user01 或 you@example.com'}"></label>
      ${register ? '<label>昵称<input id="authNickname" maxlength="20" required placeholder="2-20 个字符"></label>' : ''}
      <label>密码<input id="authPassword" type="password" autocomplete="${register ? 'new-password' : 'current-password'}" required minlength="6" placeholder="至少 6 位"></label>
      <button class="primary-btn" type="submit" id="authSubmit">${register ? '注册并登录' : '登录'}</button>
    </form>
    <p class="auth-switch">${register ? '已有账号？' : '还没有账号？'}
      <button class="link-btn" type="button" data-action="auth-mode" data-mode="${register ? 'login' : 'register'}">
        ${register ? '去登录' : '去注册'}</button></p>
    <div class="notice err" id="authError" hidden></div>
  </div>`;
}

async function submitAuth(form) {
  const account = $('#authAccount')?.value.trim();
  const password = $('#authPassword')?.value || '';
  const nickname = $('#authNickname')?.value.trim() || '';
  const errorBox = $('#authError');
  const button = $('#authSubmit');
  const register = state.authMode === 'register';
  if (!account || !password) {
    if (errorBox) { errorBox.hidden = false; errorBox.textContent = '账号和密码不能为空。'; }
    return;
  }
  if (register && (nickname.length < 2 || nickname.length > 20)) {
    if (errorBox) { errorBox.hidden = false; errorBox.textContent = '昵称需要 2-20 个字符。'; }
    return;
  }
  if (button) { button.disabled = true; button.textContent = '提交中…'; }
  try {
    const body = register ? { account, password, nickname } : { account, password };
    const data = await api(
      register ? '/api/auth/register' : '/api/auth/login',
      { method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) },
    );
    setAuth(data.token, data.user);
    // BUG-6：先 replaceState 立即同步地址栏，再手动 render；replaceState 不触发
    // hashchange，避免 location.hash 赋值与手动 render 的双渲染竞态。
    // P2-4：登录/注册成功后优先回到 ?redirect= 的原页（如游客点赞的视频页）。
    const redirect = safeRedirectTarget(parseRoute().query.get('redirect'));
    history.replaceState(null, '', redirect || '#/feed');
    await render();
    // P3-1：导航会清理旧 toast，登录反馈放到渲染完成之后，避免刚设置就被清掉。
    toast(register ? '注册成功，已自动登录' : '登录成功', 'ok');
    refreshUnread();
  } catch (error) {
    if (errorBox) {
      errorBox.hidden = false;
      errorBox.textContent = error.message || '登录失败';
    }
    toast('登录失败：' + error.message, 'err');
  } finally {
    if (button) { button.disabled = false; button.textContent = register ? '注册并登录' : '登录'; }
  }
}

async function logout() {
  try {
    if (AUTH.token) await api('/api/auth/logout', { method: 'POST', allow401: true });
  } catch { /* 已过期也按登出处理 */ }
  clearAuth();
  state.notifications = [];
  updateUnreadBadge(0);
  location.hash = '#/feed';
  await render();
  // P3-1：同上，退出反馈在导航渲染完成后再显示。
  toast('已退出登录', 'ok');
}

/* ---------------- 发布 ---------------- */

/* P2-1：通用提示抽成常量，syncPublishButtons 只在该提示仍是默认值时补写，
   不再覆盖 handlePublishFile 写入的「非视频 / 超过 30 MB」等具体原因。 */
const PUBLISH_NOTICE_DEFAULT = '请先选择视频文件（短视频 ≤60 秒；长视频 1–60 分钟，超过 60 分钟不能上传）；标题 2–100 字、标签 1–5 个。';

async function publishPage(route) {
  const tags = await ensureTags();
  state.publishTags = tags;
  // H40：刷新/切页后从 ?draft=ID 恢复草稿；只接受本人且未发布的视频，
  // 避免把他人/已发布 id 塞进发布按钮（发布接口仍有 403/409 兜底）。
  const queryDraft = Number(route && route.query ? route.query.get('draft') : 0) || 0;
  if (queryDraft && queryDraft !== Number(state.publishVideoId)) {
    try {
      const video = await api(`/api/videos/${queryDraft}`);
      const own = Boolean(AUTH.user) && Number(video.author_id) === meId();
      if (own && video.status !== 'published' && video.status !== 'deleted') {
        state.publishVideoId = queryDraft;
      } else {
        state.publishVideoId = 0;
      }
    } catch (error) {
      state.publishVideoId = 0;
    }
  }
  if (!state.publishKey) {
    state.publishKey = 'web-' + Date.now().toString(36) + '-' + Math.random().toString(36).slice(2, 8);
  }
  return `${pageHead('发布视频', '上传真实视频 → 自动转码/抽帧 → 存草稿 → 发布到 Feed')}
    ${AUTH.token ? '' : loginPrompt('登录后才能上传视频')}
    <form class="publish-form" id="publishForm" novalidate>
      <div class="dropzone" id="dropzone" role="button" tabindex="0" aria-label="选择视频文件">
        <input id="fileInput" type="file" accept="video/mp4,video/quicktime,video/*">
        <span class="dz-icon">↑</span>
        <b>点击或拖入视频</b>
        <span>MP4 / MOV · ≤ 30 MB · 短视频 ≤60 秒；长视频 1–60 分钟；超过 60 分钟不能上传</span>
        <video class="preview-video" id="previewVideo" controls hidden playsinline></video>
      </div>
      <div class="video-meta" id="videoMeta" hidden></div>
      <div class="field">
        <label for="titleInput">标题 <small>2–100 字</small></label>
        <input id="titleInput" type="text" maxlength="100" placeholder="给视频起个标题" autocomplete="off">
        <span class="counter" id="titleCounter">0/100</span>
      </div>
      <div class="field">
        <label for="descInput">简介 <small>选填 · ≤120 字</small></label>
        <textarea id="descInput" rows="3" maxlength="120" placeholder="补充说明、拍摄地点…"></textarea>
      </div>
      <div class="field">
        <label>标签（至少 1 个，最多 5 个）</label>
        <div class="tag-picker" id="tagPicker">
          ${tags.slice(0, 18).map((tag) => `<label>
            <input type="checkbox" value="${esc(tag.name)}" data-tag> #${esc(tag.name)}
          </label>`).join('')}
        </div>
      </div>
      <div class="notice" id="publishNotice">${PUBLISH_NOTICE_DEFAULT}</div>
      <div class="form-actions">
        <button class="primary-btn" type="submit" id="publishSubmit" disabled>上传并保存草稿</button>
        <button class="ghost-btn" type="button" data-action="publish-video" id="publishToFeed"
          ${state.publishVideoId ? '' : 'disabled'} data-id="${state.publishVideoId}">发布到 Feed</button>
        <span class="hint" id="publishFeedHint" role="status">先点“上传并保存草稿”，再点“发布到 Feed”</span>
        <button class="ghost-btn" type="button" data-action="reset-publish">重新选择</button>
      </div>
    </form>`;
}

/* BUG-8 / F1：按「登录 + 已选文件 + 时长 + 标签」同步按钮可用性，避免空点无反馈。
   标签是上传的硬前置：未选标签时按钮直接禁用，并用 title 说明原因；
   发布到 Feed 必须先有草稿 id，未上传时禁用并提示。 */
function syncPublishButtons() {
  const submit = $('#publishSubmit');
  const tagCount = selectedTags().length;
  const blockedReason = !AUTH.token ? '请先登录'
    : !state.publishFile ? '请先选择视频文件'
      : state.publishTooLong ? '视频超过 60 分钟，请裁剪后再上传'
        : tagCount === 0 ? '请至少选择 1 个标签'
          : tagCount > 5 ? '最多选择 5 个标签'
            : '';
  if (submit) {
    submit.disabled = Boolean(blockedReason);
    submit.title = blockedReason;
  }
  const toFeed = $('#publishToFeed');
  if (toFeed) {
    toFeed.disabled = !state.publishVideoId;
    toFeed.title = state.publishVideoId ? '' : '请先上传并保存草稿';
  }
  // F14/P2-2：title 只有悬停可见；按钮旁常驻一行可见文案，明确「先上传、再发布」两步。
  const feedHint = $('#publishFeedHint');
  if (feedHint) {
    feedHint.textContent = state.publishVideoId
      ? `草稿 #${state.publishVideoId} 已就绪，点“发布到 Feed”上线`
      : '先点“上传并保存草稿”，再点“发布到 Feed”';
    feedHint.dataset.ready = state.publishVideoId ? '1' : '0';
  }
  const notice = $('#publishNotice');
  if (notice && !state.publishFile) {
    const text = (notice.textContent || '').trim();
    // P2-1：只补默认提示；非视频 / 超 30 MB 等具体原因已由 handlePublishFile 写入，不得覆盖。
    if (!text || text === PUBLISH_NOTICE_DEFAULT) {
      notice.className = 'notice';
      notice.textContent = PUBLISH_NOTICE_DEFAULT;
    }
  }
}

/* 时长策略（2026-11-30）：短视频 ≤60 秒；长视频 1–60 分钟；>60 分钟禁用发布。
   时长以浏览器解码出的 video.duration 为准，服务端 ffprobe 再校验一次。 */
const MAX_UPLOAD_DURATION_MS = 60 * 60 * 1000;
const SHORT_VIDEO_MAX_MS = 60 * 1000;

function resetPublishDuration() {
  state.publishDurationMs = 0;
  state.publishTooLong = false;
  const meta = $('#videoMeta');
  if (meta) { meta.hidden = true; meta.className = 'video-meta'; meta.textContent = ''; }
}

function applyPublishDuration(durationMs) {
  const ms = Math.max(0, Math.round(Number(durationMs) || 0));
  state.publishDurationMs = ms;
  state.publishTooLong = ms > MAX_UPLOAD_DURATION_MS;
  const meta = $('#videoMeta');
  const notice = $('#publishNotice');
  if (meta) {
    meta.hidden = ms <= 0;
    meta.className = `video-meta${state.publishTooLong ? ' err' : ''}`;
    if (ms > 0) {
      const badge = state.publishTooLong
        ? '<span class="kind-badge over">超出上限</span>'
        : (ms > SHORT_VIDEO_MAX_MS ? '<span class="kind-badge">长视频</span>' : '<span class="kind-badge short">短视频</span>');
      const hint = state.publishTooLong
        ? '<span class="meta-hint">抖音最长 60 分钟，请裁剪后重试</span>'
        : (ms > SHORT_VIDEO_MAX_MS ? '<span class="meta-hint">1–60 分钟，按长视频发布</span>' : '<span class="meta-hint">≤60 秒</span>');
      meta.innerHTML = `<span class="duration-text">时长 ${fmtDuration(ms)}</span>${badge}${hint}`;
    }
  }
  if (notice) {
    if (state.publishTooLong) {
      notice.className = 'notice err';
      notice.textContent = `视频时长 ${fmtDuration(ms)} 超过 60 分钟上限，已禁用上传；请裁剪到 60 分钟以内。`;
    } else if (ms > 0) {
      notice.className = 'notice ok';
      notice.textContent = `已选择视频，时长 ${fmtDuration(ms)}（${ms > SHORT_VIDEO_MAX_MS ? '长视频' : '短视频'}），点击“上传并保存草稿”开始上传。`;
    }
  }
  syncPublishButtons();
}

function bindPublishDuration(preview) {
  if (!preview) return;
  const read = () => applyPublishDuration((preview.duration || 0) * 1000);
  preview.addEventListener('loadedmetadata', read, { once: true });
  if (preview.readyState >= 1 && preview.duration > 0) read();
}

function handlePublishFile(file) {
  if (!file) return;
  resetPublishDuration();
  const notice = $('#publishNotice');
  if (!file.type.startsWith('video/')) {
    state.publishFile = null;
    if (notice) { notice.className = 'notice err'; notice.textContent = '请选择视频文件（video/*）。'; }
    syncPublishButtons();
    return;
  }
  if (file.size > 30 * 1024 * 1024) {
    state.publishFile = null;
    if (notice) { notice.className = 'notice err'; notice.textContent = '文件超过 30 MB，请压缩后再试。'; }
    syncPublishButtons();
    return;
  }
  state.publishFile = file;
  const preview = $('#previewVideo');
  if (preview) {
    if (preview.dataset.url) URL.revokeObjectURL(preview.dataset.url);
    preview.removeAttribute('src');
    preview.load();
    const url = URL.createObjectURL(file);
    preview.src = url;
    preview.dataset.url = url;
    preview.hidden = false;
    bindPublishDuration(preview);
  }
  if (notice) {
    notice.className = 'notice ok';
    notice.textContent = `已选择：${file.name} · ${(file.size / 1024 / 1024).toFixed(1)} MB，正在读取时长…`;
  }
  syncPublishButtons();
}

function selectedTags() {
  return $$('#tagPicker input:checked').map((input) => input.value);
}

function validatePublish() {
  const notice = $('#publishNotice');
  const title = ($('#titleInput')?.value || '').trim();
  const tags = selectedTags();
  const file = state.publishFile;
  const fail = (message, field) => {
    if (field) field.classList.add('invalid');
    if (notice) { notice.className = 'notice err'; notice.textContent = message; }
    toast(message, 'err');
    return false;
  };
  if (!file) return fail('请先选择视频文件。', $('#dropzone'));
  if (state.publishTooLong) return fail('视频超过 60 分钟，无法上传；请裁剪到 60 分钟以内。', $('#dropzone'));
  if (title.length < 2 || title.length > 100) return fail('标题需要 2–100 个字符。', $('#titleInput'));
  if (tags.length === 0) return fail('至少选择 1 个标签。', $('#tagPicker'));
  if (tags.length > 5) return fail('最多选择 5 个标签。', $('#tagPicker'));
  return true;
}

async function uploadVideo(form) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  if (!validatePublish()) return;
  const button = $('#publishSubmit');
  const notice = $('#publishNotice');
  const data = new FormData();
  data.append('title', ($('#titleInput')?.value || '').trim());
  data.append('description', ($('#descInput')?.value || '').trim());
  const tags = selectedTags();
  data.append('tags', tags.join(','));
  data.append('video', state.publishFile);
  if (button) { button.disabled = true; button.textContent = '上传中（转码可能需要几秒）…'; }
  if (notice) { notice.className = 'notice'; notice.textContent = '正在上传并调用 ffmpeg 转码/抽帧…'; }
  try {
    const result = await api('/api/videos', {
      method: 'POST',
      headers: { 'Idempotency-Key': state.publishKey },
      body: data,
    });
    state.publishVideoId = result.video.id;
    state.allVideos = null;
    if (notice) {
      notice.className = 'notice ok';
      notice.textContent = result.idempotent
        ? `已存在同一上传（幂等键命中），视频 #${result.video.id}`
        : `上传成功：视频 #${result.video.id} 已存为草稿（${result.kind === 'long' ? '长视频' : '短视频'}）${result.transcoded ? '，已转码并抽帧' : '（转码待处理）'}。点击“发布到 Feed”上线。`;
    }
    const publishBtn = $('#publishToFeed');
    if (publishBtn) {
      publishBtn.hidden = false;
      publishBtn.disabled = false;
      publishBtn.dataset.id = String(state.publishVideoId);
    }
    toast('上传成功，已保存草稿', 'ok');
  } catch (error) {
    if (notice) {
      notice.className = 'notice err';
      notice.textContent = '上传失败：' + error.message;
      // F1：页内红字若在视口外，滚动到提示，避免「点了没反应」。
      notice.scrollIntoView({ block: 'center', behavior: 'smooth' });
    }
    toast('上传失败：' + error.message, 'err');
  } finally {
    if (button) button.textContent = '上传并保存草稿';
    // F1：恢复按钮时重走守卫，避免失败后绕过标签/文件校验。
    syncPublishButtons();
  }
}

async function publishVideo(id) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  if (!id) { toast('请先上传并保存草稿，再发布到 Feed', 'err'); return; }
  try {
    const data = await api(`/api/videos/${id}/publish`, { method: 'POST' });
    state.allVideos = null;
    state.publishVideoId = 0;
    // 新作品必须重新出现在 Feed：清空 BUG-9 的列表缓存（否则后退复用旧列表）。
    state.feed.items = [];
    state.feed.done = false;
    state.feed.cursor = 0;
    state.feed.total = 0;
    toast('已发布到 Feed', 'ok');
    location.hash = `#/video/${data.video.id}`;
    await render();
  } catch (error) {
    toast('发布失败：' + error.message, 'err');
  }
}

function bindPublish() {
  const dropzone = $('#dropzone');
  const fileInput = $('#fileInput');
  if (!dropzone || !fileInput) return;
  dropzone.addEventListener('click', (event) => {
    if (event.target.closest('video')) return;
    fileInput.click();
  });
  dropzone.addEventListener('keydown', (event) => {
    if (event.key === 'Enter' || event.key === ' ') {
      event.preventDefault();
      fileInput.click();
    }
  });
  fileInput.addEventListener('change', () => handlePublishFile(fileInput.files && fileInput.files[0]));
  ['dragenter', 'dragover'].forEach((type) => dropzone.addEventListener(type, (event) => {
    event.preventDefault();
    dropzone.classList.add('dragover');
  }));
  ['dragleave', 'drop'].forEach((type) => dropzone.addEventListener(type, (event) => {
    event.preventDefault();
    dropzone.classList.remove('dragover');
  }));
  dropzone.addEventListener('drop', (event) => {
    const file = event.dataTransfer && event.dataTransfer.files && event.dataTransfer.files[0];
    handlePublishFile(file);
  });
  const titleInput = $('#titleInput');
  const titleCounter = $('#titleCounter');
  titleInput?.addEventListener('input', () => {
    titleInput.classList.remove('invalid');
    if (titleCounter) titleCounter.textContent = `${titleInput.value.length}/100`;
  });
  $$('#tagPicker input').forEach((input) => input.addEventListener('change', () => {
    const checked = $$('#tagPicker input:checked');
    if (checked.length > 5) {
      input.checked = false;
      toast('标签最多 5 个', 'err');
    }
    $$('#tagPicker label').forEach((label) => {
      const box = label.querySelector('input');
      label.classList.toggle('checked', Boolean(box && box.checked));
    });
    // F1：标签勾选变化实时同步上传按钮的 disabled/title。
    syncPublishButtons();
  }));
  $('#publishForm')?.addEventListener('submit', (event) => {
    event.preventDefault();
    uploadVideo(event.target);
  });
}

/* ---------------- 路由与渲染 ---------------- */

/// P3-1：路由身份只用 name+id，同一页面内的 tab/筛选重渲染不算导航，不打断 toast。
function routeKey(route) {
  if (!route) return '';
  return `${route.name}:${Number(route.id) || 0}`;
}

function parseRoute() {
  const raw = location.hash.replace(/^#\/?/, '') || 'feed';
  const [pathPart, queryPart = ''] = raw.split('?');
  const segments = pathPart.split('/').filter(Boolean);
  const query = new URLSearchParams(queryPart);
  const name = segments[0] || 'feed';
  if (name === 'video' && segments[1]) return { name: 'video', id: Number(segments[1]), query };
  if (name === 'profile') return { name: 'profile', id: Number(segments[1] || meId()), query };
  if (name === 'collections') return { name: 'collections', query };
  if (name === 'collection' && segments[1]) return { name: 'collection', id: Number(segments[1]), query };
  if (name === 'settings') return { name: 'settings', query };
  if (name === 'admin' && segments[1] === 'review') return { name: 'admin-review', query };
  if (name === 'admin') return { name: 'admin', query };
  if (name === 'relations' && segments[1]) return { name: 'relations', id: Number(segments[1]), query };
  if (name === 'recycle') return { name: 'recycle', query };
  if (name === 'history') return { name: 'history', query };
  if (name === 'topic' && segments[1]) {
    let topic = segments[1];
    try { topic = decodeURIComponent(topic); } catch (error) { /* 保留原串 */ }
    return { name: 'topic', topic, query };
  }
  if (name === 'notify-settings') return { name: 'notify-settings', query };
  if (name === 'live') return { name: 'live', id: Number(segments[1] || 0), query };
  if (name === 'drafts') return { name: 'drafts', query };
  if (name === 'user' && segments[1]) return { name: 'user', id: Number(segments[1]), query };
  if (name === 'creator-stats') return { name: 'creator-stats', query };
  if (['feed', 'search', 'publish', 'messages', 'login'].includes(name)) return { name, query };
  return { name: 'feed', query };
}

/// P3-1：优先回浏览器历史（保留 feed 筛选与滚动位置）；直接从外部打开详情页时回推荐流。
function goBack() {
  if (state.internalNav > 0) {
    window.history.back();
    return;
  }
  location.hash = '#/feed';
}

function setActiveTab(name) {
  const map = { feed: 'feed', video: 'feed', search: 'search', topic: 'feed', publish: 'publish', messages: 'messages', profile: 'profile', 'creator-stats': 'profile', drafts: 'profile', user: 'profile', recycle: 'profile', history: 'profile', settings: 'profile', 'notify-settings': 'profile', 'admin-review': 'profile', collections: 'profile', collection: 'profile' };
  document.querySelectorAll('.tab').forEach((tab) => {
    tab.classList.toggle('active', tab.dataset.tab === map[name]);
  });
}

async function render() {
  const route = parseRoute();
  // BUG-10：登录态下地址栏仍是 #/login 时同步到 #/feed，避免页面与 URL 不一致。
  // P2-4：带合法 redirect 时回原页（例如另一标签页已完成登录后的回跳）。
  if (route.name === 'login' && AUTH.user) {
    location.replace(safeRedirectTarget(route.query.get('redirect')) || '#/feed');
    return;
  }
  const previous = state.route;
  // P3-1：只有真正的页面切换才清 toast；同页重渲染（保存设置、轮询）保留反馈。
  if (previous && routeKey(previous) !== routeKey(route)) clearToast();
  if (previous && previous.name === 'feed') state.feedScroll = window.scrollY;
  state.feedRestore = Boolean(
    route.name === 'feed' && previous && previous.name !== 'feed' &&
    state.feed.items.length > 0);
  state.route = route;
  if (route.name !== 'video' || Number(route.id) !== Number(state.replyVideoId)) {
    state.replyTo = 0;
    state.replyUser = '';
  }
  state.replyVideoId = route.name === 'video' ? Number(route.id) : 0;
  setActiveTab(route.name);
  state.feedObserver?.disconnect();
  stopDmPolling();
  stopMessagesPolling();
  stopLivePolling();
  stopDanmakuPolling();
  // H11：推流绑定自己的房间——进入**另一个**具体直播间前必须停掉本机推流，
  // 否则会用自己的画面顶掉对方主播（串房顶流）。首页/消息/搜索/直播列表
  // 仍按用户既定规则不停播（只有 id>0 且不是推流所在房间才停）。
  if (route.name === 'live' && Number(route.id) > 0 && state.liveCamera
      && Number(route.id) !== Number(state.liveCamera.sessionId)) {
    stopCameraPublish();
    stopLiveHeartbeat();
  }
  // 推流中（主播已切到其他页面）保留心跳：否则 100 分钟后房间会被误判结束。
  if (!state.liveCamera) stopLiveHeartbeat();
  stopLiveHls();
  stopLiveWhep();
  // 2026-12-03 用户明确要求：切路由/看别的页面**不能**停止推流。
  // 只有主播点「停止共享 / 停止摄像头 / 结束直播」才停（见 live-camera /
  // live-screen / live-end 分支与 stopCameraPublish 的其它调用点）。
  state.liveActive = false;
  state.liveIsHost = false;
  state.liveHostId = 0;
  state.liveSending = false;
  state.liveViewers = [];
  state.liveViewerCount = 0;
  state.liveKnownViewers = new Set();
  state.liveViewersInit = false;
  closeModal();
  const token = ++state.renderToken;
  const view = $('#view');
  view.innerHTML = loadingView(route);
  if (!state.feedRestore) window.scrollTo(0, 0);
  try {
    let html;
    if (route.name === 'video') html = await videoPage(route);
    else if (route.name === 'profile') html = await profilePage(route);
    else if (route.name === 'search') html = await searchPage(route);
    else if (route.name === 'messages') html = await messagesPage(route);
    else if (route.name === 'live') html = await livePage(route);
    else if (route.name === 'user') html = await userAliasPage(route);
    else if (route.name === 'drafts') html = await draftsPage();
    else if (route.name === 'publish') html = await publishPage(route);
    else if (route.name === 'settings') html = await settingsPage();
    else if (route.name === 'notify-settings') html = await notifySettingsPage();
    else if (route.name === 'recycle') html = await recyclePage();
    else if (route.name === 'history') html = await historyPage(route);
    else if (route.name === 'topic') html = await topicPage(route);
    else if (route.name === 'admin-review') html = await adminReviewPage();
    else if (route.name === 'admin') html = await adminPage(route);
    else if (route.name === 'relations') html = await relationsPage(route);
    else if (route.name === 'creator-stats') html = await creatorStatsPage();
    else if (route.name === 'collections') html = await collectionsPage();
    else if (route.name === 'collection') html = await collectionPage(route);
    else if (route.name === 'login') html = authPage();
    else html = await feedPage();
    if (token !== state.renderToken) return;
    view.innerHTML = html;
    afterRender(route);
  } catch (error) {
    if (token !== state.renderToken) return;
    view.innerHTML = errorView(error);
  }
}

/* P3-1：弹幕输入框 Enter 发送。与「发送」按钮共用 sendLiveMessage()。
   Shift+Enter / Ctrl+Enter / Alt+Enter 不发送：Shift+Enter 保留「换行」语义
   （当前是单行 input，即不动作且不拦截原生行为）；输入法组合态的回车
   （isComposing / keyCode 229）用于确认候选词，必须放行，否则中文用户无法选词。 */
function bindLiveComposer() {
  const input = $('#liveInput');
  if (!input) return;
  input.addEventListener('keydown', (event) => {
    if (event.key !== 'Enter') return;
    if (event.isComposing || event.keyCode === 229) return;
    if (event.shiftKey || event.altKey || event.ctrlKey || event.metaKey) return;
    event.preventDefault();
    sendLiveMessage(Number(state.route && state.route.id) || 0);
  });
}

function afterRender(route) {
  if (route.name === 'live' && Number(route.id) > 0 && state.liveActive) startLivePolling(Number(route.id));
  // H1：只有主播本人需要心跳（观众 join 已覆盖在线统计）。
  if (route.name === 'live' && Number(route.id) > 0 && state.liveActive
      && state.liveIsHost) startLiveHeartbeat(Number(route.id));
  // 推流中切走再回来：重新接上本地预览（WHIP 连接从未断开）。
  if (route.name === 'live' && state.liveActive && state.liveIsHost
      && state.liveCamera) restoreLivePublish();
  if (route.name === 'live' && state.liveWhepRequested) startLiveWhep();
  else if (route.name === 'live' && state.liveHlsRequested) startLiveHls();
  if (route.name === 'live') {
    bindLiveComposer();
    // H39：首屏 50 条弹幕按 id 升序渲染，容器默认停在最早一条；
    // 进房应直接看到最新弹幕（后续轮询追加也按「贴底」判定继续跟随）。
    const chat = $('#liveChat');
    if (chat) chat.scrollTop = chat.scrollHeight;
  }
  if (route.name === 'feed') {
    setupFeedObserver();
    if (state.feedRestore) {
      const target = Number(state.feedScroll) || 0;
      state.feedRestore = false;
      // 封面懒加载会撑高文档，单次 scrollTo 会被截断到当时的最大滚动高度；
      // 反复校正直到到位（上限约 2s），再放弃（BUG-9）。
      let tries = 0;
      const restore = () => {
        window.scrollTo(0, target);
        if (Math.abs(window.scrollY - target) > 2 && tries++ < 24) {
          window.setTimeout(restore, 80);
        }
      };
      restore();
    }
  }
  if (route.name === 'video') {
    const player = $('#player');
    const wrap = $('#playerWrap');
    if (player && wrap) {
      player.addEventListener('error', () => wrap.classList.add('failed'));
      const source = player.querySelector('source');
      if (source) source.addEventListener('error', () => wrap.classList.add('failed'));
      setupVideoController(player, Number(route.id));
      // H45：弹幕层与播放器共用 currentTime；自动播放被拦截时由 play 事件再启动轮询。
      setupDanmaku(player, Number(route.id));
      tryAutoPlay(player);
    }
    $('#commentForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      submitComment(event.target);
    });
    setupCommentCounter();
    $('#editVideoForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      saveVideoEdit(event.target);
    });
  }
  if (route.name === 'messages') {
    $('#dmForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      sendDm(event.target);
    });
    // F5：站内转发预填只消费一次；把 ?text= 从地址栏去掉，避免刷新后覆盖用户编辑。
    if (state.dmDraft) {
      const input = $('#dmInput');
      if (input) input.value = state.dmDraft;
      state.dmDraft = '';
      if (state.dmPeer > 0 && route.query && route.query.get('text')) {
        history.replaceState(null, '', `#/messages?dm=${state.dmPeer}`);
      }
    }
    const view = $('#view');
    if (view && $('#dmList')) view.scrollTop = view.scrollHeight;
    startDmPolling();
    startMessagesPolling();
  }
  if (route.name === 'notify-settings') {
    $('#dndForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      saveNotificationSettings();
    });
    $('#teenForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      saveTeenMode();
    });
  }
  if (route.name === 'settings') {
    $('#passwordForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      changePassword();
    });
    // F6：青少年模式是开关，勾选即保存（无需再点保存按钮）。
    $('#teenEnabled')?.addEventListener('change', () => { saveTeenMode(); });
    // H86：竖屏模式开关——立即生效并回到首页；关闭时回到桌面版首页。
    $('#uiModePortrait')?.addEventListener('change', (event) => {
      const on = Boolean(event.target.checked);
      if (window.DouyinPortrait) {
        window.DouyinPortrait.setMode(on ? 'portrait' : 'desktop');
      } else {
        try { localStorage.setItem('douyin_ui_mode', on ? 'portrait' : 'desktop'); } catch (error) { /* 隐私模式忽略 */ }
      }
      if (on) {
        if (location.hash !== '#/feed') location.hash = '#/feed';
      } else if (location.hash !== '#/feed') {
        location.hash = '#/feed';
        window.setTimeout(() => toast('已切回桌面版', 'ok'), 420);
      } else {
        toast('已切回桌面版', 'ok');
        render();
      }
    });
  }
  if (route.name === 'login') {
    $('#authForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      submitAuth(event.target);
    });
  }
  if (route.name === 'publish') {
    $('#fileInput')?.addEventListener('change', (event) => {
      handlePublishFile(event.target.files && event.target.files[0]);
      syncPublishButtons();
    });
    $('#titleInput')?.addEventListener('input', syncPublishButtons);
    $('#tagPicker')?.addEventListener('change', syncPublishButtons);
    syncPublishButtons();
  }
  if (route.name === 'profile') {
    $('#editProfileForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      saveProfile(event.target);
    });
  }
  if (route.name === 'collections') {
    $('#collectionCreateForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      createCollection(event.target);
    });
  }
  if (route.name === 'search') {
    const input = $('#searchInput');
    if (!input) return;
    let timer = 0;
    input.addEventListener('input', () => {
      clearTimeout(timer);
      const value = input.value.trim();
      if (!value) {
        const box = $('#searchSuggest');
        if (box) box.innerHTML = '';
        return;
      }
      timer = window.setTimeout(() => {
        loadSuggestions(value);
        runSearch(value, false);
      }, 240);
    });
    input.addEventListener('keydown', (event) => {
      if (event.key === 'Enter') {
        event.preventDefault();
        clearTimeout(timer);
        runSearch(input.value, true);
      }
    });
  }
  if (route.name === 'publish') bindPublish();
}

async function refreshHealth() {
  const badge = $('#apiStatus');
  if (!badge) return;
  try {
    await api('/healthz');
    badge.dataset.state = 'ok';
    badge.textContent = 'API 在线';
  } catch {
    badge.dataset.state = 'err';
    badge.textContent = 'API 离线';
  }
}

/* 事件委托：所有按钮通过 data-action 分发，避免每次渲染重复绑定。 */
document.addEventListener('click', (event) => {
  const trigger = event.target.closest('[data-action]');
  if (!trigger) return;
  const action = trigger.dataset.action;
  switch (action) {
    case 'back':
      goBack();
      break;
    case 'play-video': {
      const player = $('#player');
      const hint = $('#autoplayHint');
      if (!player) break;
      if (hint) hint.hidden = true;
      player.play().catch((error) => {
        if (hint) {
          hint.hidden = false;
          hint.textContent = '▶ 点击播放';
          hint.title = String((error && error.name) || '');
        }
        toast(error && error.name === 'NotAllowedError'
          ? '浏览器不允许自动播放，请点击播放'
          : '播放失败，请重试', 'err');
      });
      break;
    }
    case 'retry':
    case 'refresh':
      render();
      refreshHealth();
      break;
    case 'like':
      likeVideo(trigger);
      break;
    case 'follow':
      followUser(trigger);
      break;
    case 'favorite':
      toggleFavorite(trigger);
      break;
    case 'share':
      shareVideo(trigger.dataset.id);
      break;
    case 'danmaku-toggle':
      toggleDanmaku();
      break;
    case 'speed': {
      const speed = saveSpeed(trigger.dataset.speed);
      const player = $('#player');
      if (player) player.playbackRate = speed;
      $$('.speed-btn').forEach((btn) => btn.classList.toggle(
        'active', Number(btn.dataset.speed) === speed));
      toast(`倍速 ${speed}x`, 'ok');
      break;
    }
    case 'like-comment':
      likeComment(trigger);
      break;
    case 'watch-later':
      toggleWatchLater(trigger);
      break;
    case 'collection-pick':
      openCollectionPicker(Number(trigger.dataset.id) || 0);
      break;
    case 'collection-add':
      addToCollection(Number(trigger.dataset.id) || 0,
        Number(trigger.dataset.video) || 0, trigger);
      break;
    case 'collection-pick-close':
      closeModal();
      break;
    case 'collection-new':
      state.collectionFormOpen = true;
      render();
      break;
    case 'collection-new-cancel':
      state.collectionFormOpen = false;
      render();
      break;
    case 'collection-remove':
      removeFromCollection(Number(trigger.dataset.id) || 0,
        Number(trigger.dataset.video) || 0);
      break;
    case 'collection-delete':
      deleteCollection(Number(trigger.dataset.id) || 0,
        trigger.dataset.title || '', trigger.dataset.redirect === '1');
      break;
    case 'history-tab':
      location.hash = trigger.dataset.tab === 'later' ? '#/history?tab=later' : '#/history';
      break;
    case 'history-remove':
      removeHistoryItem(Number(trigger.dataset.id), 'recent');
      break;
    case 'watch-later-remove':
      removeHistoryItem(Number(trigger.dataset.id), 'later');
      break;
    case 'history-clear':
      clearHistory();
      break;
    case 'theme':
      applyTheme(trigger.dataset.theme);
      toast(currentTheme() === 'light' ? '已切换到日间模式' : '已切换到夜间模式', 'ok');
      render();
      break;
    case 'focus-comment': {
      const input = $('#commentInput');
      if (input) {
        input.scrollIntoView({ block: 'center', behavior: 'smooth' });
        input.focus({ preventScroll: true });
      }
      break;
    }
    case 'reply-comment': {
      state.replyTo = Number(trigger.dataset.id) || 0;
      state.replyUser = trigger.dataset.user || '';
      syncReplyComposer(true);
      break;
    }
    case 'cancel-reply':
      state.replyTo = 0;
      state.replyUser = '';
      syncReplyComposer(true);
      break;
    case 'more-feed':
      loadMoreFeed().then(() => setupFeedObserver());
      break;
    case 'feed-tab':
      state.feed.tab = trigger.dataset.tab === 'following' ? 'following' : 'recommend';
      render();
      break;
    case 'reset-seen':
      clearSeen();
      state.feed.tab = 'recommend';
      render();
      break;
    case 'search-type':
      state.searchType = trigger.dataset.type || 'video';
      render();
      break;
    case 'search-sort':
      state.searchSort = trigger.dataset.sort || 'hot';
      render();
      break;
    case 'search-suggest': {
      const text = trigger.dataset.q || '';
      const input = $('#searchInput');
      if (input) input.value = text;
      runSearch(text, true);
      break;
    }
    case 'search-submit': {
      const input = $('#searchInput');
      if (!input) break;
      if (!input.value.trim()) {
        toast('请输入搜索关键词', 'err');
        input.focus();
        break;
      }
      runSearch(input.value, true);
      break;
    }
    case 'search-clear': {
      const input = $('#searchInput');
      if (input) input.value = '';
      runSearch('', true);
      break;
    }
    case 'search-tag': {
      const tag = trigger.dataset.tag || '';
      const input = $('#searchInput');
      if (input) input.value = tag;
      runSearch(tag, true);
      break;
    }
    case 'msg-filter': {
      const filter = trigger.dataset.filter || 'all';
      document.querySelectorAll('#msgSeg button').forEach((button) => {
        button.classList.toggle('active', button.dataset.action === 'msg-filter' && button.dataset.filter === filter);
      });
      renderNotificationFilter(filter);
      break;
    }
    case 'read-notification':
      markNotificationRead(trigger);
      break;
    case 'mark-read':
      markAllRead();
      break;
    case 'save-privacy':
      savePrivacy();
      break;
    case 'logout-all':
      logoutAll();
      break;
    case 'delete-account':
      deleteAccount();
      break;
    case 'pin-video':
      setVideoPin(Number(trigger.dataset.id), true);
      break;
    case 'unpin-video':
      setVideoPin(Number(trigger.dataset.id), false);
      break;
    case 'remove-follower':
      removeFollower(Number(trigger.dataset.id));
      break;
    case 'admin-ban':
      adminSetBan(Number(trigger.dataset.id), true);
      break;
    case 'admin-unban':
      adminSetBan(Number(trigger.dataset.id), false);
      break;
    case 'admin-takedown':
      adminSetTakenDown(Number(trigger.dataset.id), true);
      break;
    case 'admin-restore':
      adminSetTakenDown(Number(trigger.dataset.id), false);
      break;
    case 'edit-profile':
      state.editingProfile = true;
      render();
      break;
    case 'edit-cancel':
      state.editingProfile = false;
      render();
      break;
    case 'profile-tab':
      state.profileTab = trigger.dataset.tab || 'works';
      render();
      break;
    case 'profile-share':
      toast(location.origin + location.pathname + '#/profile/' + trigger.dataset.id);
      break;
    case 'auth-mode':
      state.authMode = trigger.dataset.mode === 'register' ? 'register' : 'login';
      render();
      break;
    case 'logout':
      logout();
      break;
    case 'continue-draft':
      state.publishVideoId = Number(trigger.dataset.id) || 0;
      location.hash = `#/publish?draft=${state.publishVideoId}`;
      break;
    case 'delete-draft':
      deleteDraft(Number(trigger.dataset.id) || 0);
      break;
    case 'reset-publish':
      state.publishFile = null;
      state.publishVideoId = 0;
      state.publishKey = '';
      resetPublishDuration();
      render();
      break;
    case 'publish-video':
      publishVideo(Number(trigger.dataset.id));
      break;
    case 'submit-comment': {
      const form = trigger.closest('form');
      if (form) {
        event.preventDefault();
        submitComment(form);
      }
      break;
    }
    case 'live-start': {
      if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; break; }
      const input = $('#liveTitle');
      const title = input ? input.value.trim() : '';
      if (!title) { toast('请填写直播标题', 'err'); break; }
      // H4（抖音三段式）：点「开始直播」才请求摄像头；拿不到流就留在开播页，
      // 不创建房间，避免一场没有主播画面的空直播。
      trigger.disabled = true;
      startLiveFlow(title).finally(() => {
        // 失败时留在开播页可重试；成功已跳走，按钮随页面销毁。
        if (trigger.isConnected) trigger.disabled = false;
      });
      break;
    }
    case 'live-camera': {
      if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; break; }
      const id = Number(trigger.dataset.id) || Number(state.route && state.route.id) || 0;
      if (!id) break;
      // 已在该模式时按钮是「停止」；另一模式在跑时先停旧流，同一时刻只推一路。
      if (state.liveCamera) {
        const wasCamera = state.liveCamera.mode === 'camera';
        stopCameraPublish();
        updatePublishButtons();
        toast(wasCamera ? '已停止摄像头推流' : '已停止屏幕共享，切换到摄像头', 'ok');
        if (wasCamera) break;
      }
      trigger.disabled = true;
      trigger.textContent = '连接中…';
      startCameraPublish(id).then(() => updatePublishButtons());
      break;
    }
    case 'live-screen': {
      if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; break; }
      const id = Number(trigger.dataset.id) || Number(state.route && state.route.id) || 0;
      if (!id) break;
      if (state.liveCamera) {
        const wasScreen = state.liveCamera.mode === 'screen';
        stopCameraPublish();
        updatePublishButtons();
        toast(wasScreen ? '已停止屏幕共享' : '已停止摄像头推流，切换到屏幕共享', 'ok');
        if (wasScreen) break;
      }
      trigger.disabled = true;
      trigger.textContent = '选择中…';
      startScreenPublish(id).then(() => updatePublishButtons());
      break;
    }
    case 'live-end': {
      const id = Number(trigger.dataset.id) || 0;
      if (!id) break;
      // G1：先停 WHIP 推流并留 400ms 让 MediaMTX 结束录制、把最后一段 fmp4
      // 落盘，再请求结束直播——服务端在 live-end 里同步把录像转成回放。
      stopCameraPublish();
      trigger.disabled = true;
      window.setTimeout(() => {
        api(`/api/live/${id}/end`, { method: 'POST' })
          .then(() => { toast('直播已结束', 'ok'); render(); })
          .catch((error) => {
            trigger.disabled = false;
            toast('结束失败：' + error.message, 'err');
          });
      }, 400);
      break;
    }
    case 'live-send': {
      // P3-1：与输入框 Enter 共用同一发送入口（含发送中互斥）。
      sendLiveMessage(trigger.dataset.id);
      break;
    }
    case 'live-viewers-all': {
      const id = Number(state.route && state.route.id) || 0;
      if (id) openLiveViewersDialog(id);
      break;
    }
    case 'live-viewers-close':
      closeModal();
      break;
    case 'dm-open': {
      const peer = Number(trigger.dataset.id) || 0;
      if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; break; }
      if (!peer) break;
      state.msgTab = 'dm';
      state.dmPeer = peer;
      state.dmPeerUser = null;
      state.dmMessages = [];
      state.dmDraft = '';
      location.hash = `#/messages?dm=${peer}`;
      break;
    }
    case 'msg-tab': {
      state.msgTab = trigger.dataset.tab === 'dm' ? 'dm' : 'notif';
      state.dmPeer = 0;
      state.dmPeerUser = null;
      state.dmMessages = [];
      state.dmDraft = '';
      state.conversations = null;
      if (location.hash !== '#/messages') location.hash = '#/messages';
      else render();
      break;
    }
    case 'open-dm': {
      const peer = Number(trigger.dataset.id) || 0;
      state.msgTab = 'dm';
      state.dmPeer = peer;
      state.dmPeerUser = null;
      state.dmMessages = [];
      state.dmDraft = '';
      state.conversations = null;
      location.hash = `#/messages?dm=${peer}`;
      break;
    }
    case 'dm-back':
      state.dmPeer = 0;
      state.dmPeerUser = null;
      state.dmMessages = [];
      state.dmDraft = '';
      state.conversations = null;
      if (location.hash !== '#/messages') location.hash = '#/messages';
      else render();
      break;
    case 'report':
      openReportDialog(trigger.dataset.type || 'video', Number(trigger.dataset.id) || 0,
        trigger.dataset.label || '');
      break;
    case 'report-cancel':
      closeModal();
      break;
    case 'block':
      toggleBlock(Number(trigger.dataset.id) || 0, trigger.dataset.blocked === 'true');
      break;
    case 'edit-video':
      state.editVideoId = Number(trigger.dataset.id) || 0;
      render();
      break;
    case 'cancel-edit-video':
      state.editVideoId = 0;
      render();
      break;
    case 'delete-video':
      deleteVideo(Number(trigger.dataset.id) || 0);
      break;
    case 'restore-video':
      restoreVideo(Number(trigger.dataset.id) || 0);
      break;
    case 'admin-tab':
      state.adminTab = trigger.dataset.tab === 'reports' ? 'reports' : 'queue';
      render();
      break;
    case 'review-approve':
      reviewApprove(Number(trigger.dataset.id) || 0);
      break;
    case 'review-reject':
      openReviewReject(Number(trigger.dataset.id) || 0);
      break;
    case 'review-reject-submit':
      submitReviewReject(Number(trigger.dataset.id) || 0);
      break;
    case 'handle-report':
      handleReport(Number(trigger.dataset.id) || 0, trigger.dataset.handle || 'dismiss');
      break;
    default:
      break;
  }
});

window.addEventListener('hashchange', () => { state.internalNav += 1; });
window.addEventListener('hashchange', render);
// P3-2：标签页重新可见/窗口获得焦点时立即刷新消息页，不等下一轮 4s 轮询。
document.addEventListener('visibilitychange', () => {
  if (document.visibilityState === 'visible') refreshMessagesPage().catch(() => {});
});
window.addEventListener('focus', () => { refreshMessagesPage().catch(() => {}); });
// BUG-13：举报/分享弹窗支持 Esc 关闭，不必只能点「取消」。
document.addEventListener('keydown', (event) => {
  if (event.key === 'Escape') closeModal();
});
$('#refreshBtn')?.addEventListener('click', () => { render(); refreshHealth(); });
$('#apiStatus')?.addEventListener('click', refreshHealth);

async function bootstrap() {
  await restoreAuth();
  await render();
  refreshHealth();
  refreshUnread();
  /* 6.5 推送降级：无 WS 推送通道时每 30 秒轮询未读数（私信页另有 30 s 轮询）。 */
  window.setInterval(refreshUnread, 30000);
}

bootstrap();
