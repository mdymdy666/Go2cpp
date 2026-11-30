'use strict';

/* Go2Cpp 抖音演示前端：无框架、hash 路由、移动端优先。
   本轮接入真实登录（Bearer token 存 localStorage）、上传发布、评论、收藏、
   通知已读、资料编辑；读接口（feed/详情/搜索）保持匿名可访问。 */

const $ = (selector, root = document) => root.querySelector(selector);
const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));
const PAGE_SIZE = 8;

const AUTH = {
  token: localStorage.getItem('douyin_token') || '',
  user: null,
};

const state = {
  route: null,
  renderToken: 0,
  users: null,
  tags: null,
  allVideos: null,
  feed: { items: [], cursor: 0, done: false, loading: false, count: 0 },
  feedObserver: null,
  notifications: [],
  publishFile: null,
  publishTags: [],
  publishKey: '',
  publishVideoId: 0,
  authMode: 'login',
  replyTo: 0,
  replyUser: '',
  replyVideoId: 0,
  profileTab: 'works',
  editingProfile: false,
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
  return AUTH.user ? Number(AUTH.user.id) : 1;
}

function setAuth(token, user) {
  AUTH.token = token || '';
  AUTH.user = user || null;
  if (token) localStorage.setItem('douyin_token', token);
  else localStorage.removeItem('douyin_token');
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
  if (profileTab) profileTab.href = `#/profile/${meId()}`;
}

async function restoreAuth() {
  if (!AUTH.token) return;
  try {
    AUTH.user = await api('/api/auth/me', { allow401: true });
  } catch {
    clearAuth();
  }
  updateAuthEntry();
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
function toast(message, kind = 'info') {
  const el = $('#toast');
  if (!el) return;
  el.textContent = message;
  el.dataset.kind = kind;
  el.classList.add('show');
  clearTimeout(toastTimer);
  toastTimer = window.setTimeout(() => el.classList.remove('show'), 2800);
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
    throw new ApiError(0, error.message || '网络不可达');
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
  const status = error instanceof ApiError && error.status ? `HTTP ${error.status} · ` : '';
  return `<section class="state"><span class="state-icon">!</span>
    <h2>加载失败</h2><p>${esc(status + (error && error.message ? error.message : '未知错误'))}</p>
    <button class="primary-btn" type="button" data-action="retry">重试</button>
    <p class="hint">如果持续失败，请确认 douyin --serve 运行在 127.0.0.1:30080</p></section>`;
}

function pageHead(title, subtitle, right = '') {
  return `<div class="page-head"><div><h1>${esc(title)}</h1><p>${esc(subtitle)}</p></div>${
    right ? `<span class="count">${esc(right)}</span>` : ''
  }</div>`;
}

/* ---------------- Feed ---------------- */

function feedCard(video) {
  const user = userOf(video);
  const cover = asset(video.cover);
  const authorAvatar = user ? avatar(user.nickname, asset(user.avatar)) : avatar(video.author, '');
  const tags = (video.tags || []).slice(0, 4)
    .map((tag) => `<a class="tag" href="#/search?q=${encodeURIComponent(tag)}">#${esc(tag)}</a>`)
    .join('');
  return `<article class="video-card">
    <a class="cover" href="#/video/${video.id}" aria-label="播放 ${esc(video.title)}">
      <img src="${esc(cover)}" alt="${esc(video.title)}封面" loading="lazy" onerror="this.style.opacity=0">
      <span class="play-badge">▶</span>
      <span class="duration">${fmtDuration(video.duration_ms)}</span>
    </a>
    <div class="card-body">
      <h3 class="card-title"><a href="#/video/${video.id}">${esc(video.title)}</a></h3>
      <div class="card-meta">
        <a class="author" href="#/profile/${video.author_id}">${authorAvatar}<span>${esc(video.author)}</span></a>
        <span class="likes">♥ <b>${fmtCount(video.like_count)}</b></span>
      </div>
      <div class="tags">${tags}</div>
    </div>
  </article>`;
}

async function feedPage() {
  state.feed = { items: [], cursor: 0, done: false, loading: false, count: 0 };
  const [feed, stats] = await Promise.all([
    api(`/api/feed?limit=${PAGE_SIZE}`),
    api('/api/stats').catch(() => null),
    ensureUsers().catch(() => null),
  ]);
  const items = feed.items || [];
  state.feed.items = items;
  state.feed.count = items.length;
  state.feed.cursor = items.length ? items[items.length - 1].id : 0;
  state.feed.done = items.length < PAGE_SIZE;

  const right = stats ? `${stats.videos} 视频 · ${stats.users} 用户` : '';
  const cards = items.map(feedCard).join('');
  const body = items.length
    ? `<div class="feed-grid" id="feedList">${cards}</div>
       <div class="feed-more" id="feedSentinel">${state.feed.done ? '已经到底了 · 共 ' + items.length + ' 条' : '上滑加载更多'}</div>`
    : emptyView('影', '还没有视频', '运行 <code>python3 scripts/seed_data.py</code> 生成 60 条种子视频后刷新。',
        '<button class="primary-btn" type="button" data-action="retry">重新加载</button>');

  return pageHead('推荐', '真实种子数据 · 全部 AAC 有声', right) + body;
}

async function loadMoreFeed() {
  if (state.feed.loading || state.feed.done) return;
  state.feed.loading = true;
  const sentinel = $('#feedSentinel');
  if (sentinel) sentinel.textContent = '加载中…';
  try {
    const query = state.feed.cursor ? `&before_id=${state.feed.cursor}` : '';
    const data = await api(`/api/feed?limit=${PAGE_SIZE}${query}`);
    const items = data.items || [];
    if (!items.length) {
      state.feed.done = true;
    } else {
      const list = $('#feedList');
      if (list) list.insertAdjacentHTML('beforeend', items.map(feedCard).join(''));
      state.feed.count += items.length;
      state.feed.cursor = items[items.length - 1].id;
      if (items.length < PAGE_SIZE) state.feed.done = true;
    }
    if (sentinel) {
      sentinel.textContent = state.feed.done
        ? `已经到底了 · 共 ${state.feed.count} 条`
        : '上滑加载更多';
    }
  } catch (error) {
    if (sentinel) {
      sentinel.innerHTML = `<button class="ghost-btn" type="button" data-action="more-feed">加载失败，点击重试</button>`;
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

function commentHtml(comment, replies = [], orphan = false) {
  const reply = Number(comment.parent_id) > 0;
  const selfName = AUTH.user ? String(AUTH.user.nickname || '') : '';
  const parentUser = reply ? String(comment.parent_user || '').trim() : '';
  const showAt = Boolean(parentUser) && parentUser !== selfName;
  const target = reply
    ? `<span class="reply-target"${parentUser ? ` data-parent-user="${esc(parentUser)}"` : ''}>回复${showAt ? ` @${esc(parentUser)}：` : '：'}</span>`
    : '';
  const nested = (replies || []).map((child) => commentHtml(child, [], false)).join('');
  return `<article class="comment${reply ? ' reply' : ''}${orphan ? ' orphan' : ''}"
    data-comment-id="${comment.id}" data-parent-id="${Number(comment.parent_id) || 0}" data-depth="${reply ? 1 : 0}">
    <div class="comment-row">
      ${avatar(comment.user, '')}
      <div class="comment-body">
        <div class="comment-top"><b>${esc(comment.user)}</b><time>${timeAgo(comment.created_at)}</time></div>
        <p>${target}${esc(comment.content)}</p>
        <button class="link-btn" type="button" data-action="reply-comment"
          data-id="${comment.id}" data-user="${esc(comment.user)}">回复</button>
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
  return { roots, replies, orphans };
}

function commentListHtml(items) {
  const { roots, replies, orphans } = groupComments(items);
  if (!roots.length && !orphans.length) {
    return '<p class="hint" style="padding:14px 0">还没有评论，来抢沙发。</p>';
  }
  const body = roots.map((comment) => commentHtml(comment, replies.get(comment.id) || [])).join('');
  if (!orphans.length) return body;
  const note = `<p class="hint orphan-note">以下 ${orphans.length} 条回复的原评论不在当前页（已翻页或未加载），无法嵌套显示。</p>`;
  return body + `<div class="comment-orphans">${note}${orphans
    .map((comment) => commentHtml(comment, [], true))
    .join('')}</div>`;
}

async function videoPage(route) {
  const id = Number(route.id);
  if (!id) return errorView(new ApiError(400, '视频 id 非法'));
  const [video, comments] = await Promise.all([
    api(`/api/videos/${id}`),
    api(`/api/videos/${id}/comments?limit=50`),
    ensureUsers().catch(() => null),
  ]);
  const user = userOf(video);
  const authorAvatar = user ? avatar(user.nickname, asset(user.avatar)) : avatar(video.author, '');
  const tags = (video.tags || [])
    .map((tag) => `<a class="tag" href="#/search?q=${encodeURIComponent(tag)}">#${esc(tag)}</a>`)
    .join('');
  const commentItems = comments.items || [];
  const commentHtmlAll = commentListHtml(commentItems);
  const isMine = AUTH.user && video.author_id === Number(AUTH.user.id);
  const favorited = Boolean(video.favorited);

  return `<div class="detail">
    <div class="player-wrap" id="playerWrap">
      <video class="player" id="player" controls playsinline preload="metadata" poster="${esc(asset(video.cover))}">
        <source src="${esc(asset(video.video))}" type="video/mp4">
      </video>
      <div class="player-fallback">视频加载失败<br><span class="hint">${esc(video.video)}</span></div>
    </div>
    <div class="detail-side">
      <div class="author-row">
        <a href="#/profile/${video.author_id}">${authorAvatar}</a>
        <div class="who"><b>${esc(video.author)}</b><span>@${esc(user ? user.username : 'user' + video.author_id)}</span></div>
        ${isMine ? '' : `<button class="ghost-btn" type="button" data-action="follow" data-id="${video.author_id}">关注</button>`}
      </div>
      <h1 class="detail-title">${esc(video.title)}</h1>
      <p class="detail-desc">${esc(video.description)}</p>
      <div class="tags">${tags}</div>
      <div class="stat-row">
        <span><b>${fmtCount(video.play_count)}</b>播放</span>
        <span><b data-like-count data-raw="${video.like_count}">${fmtCount(video.like_count)}</b>点赞</span>
        <span><b>${fmtCount(video.comment_count)}</b>评论</span>
        <span><b data-fav-count data-raw="${video.favorite_count}">${fmtCount(video.favorite_count)}</b>收藏</span>
      </div>
      <div class="action-row">
        <button class="action-btn" type="button" data-action="like" data-id="${video.id}">
          ♥ <span data-like-count data-raw="${video.like_count}">${fmtCount(video.like_count)}</span>
        </button>
        <button class="action-btn" type="button" data-action="focus-comment">评论 <span data-comment-total>${commentItems.length}</span></button>
        <button class="action-btn${favorited ? ' liked' : ''}" type="button" data-action="favorite"
          data-id="${video.id}" data-favorited="${favorited ? 'true' : 'false'}">
          ${favorited ? '★ 已收藏' : '☆ 收藏'}
        </button>
        <button class="action-btn" type="button" data-action="share" data-id="${video.id}">↗ 分享</button>
      </div>
      <section>
        <h2 class="section-title" style="margin:16px 0 10px">评论 <span data-comment-total>${commentItems.length}</span></h2>
        ${AUTH.user ? `<form class="comment-form" id="commentForm">
          <input id="commentInput" type="text" maxlength="200"
            placeholder="${state.replyTo ? '回复 @' + esc(state.replyUser) : '说点什么…'}" autocomplete="off">
          <button class="ghost-btn" type="button" id="cancelReplyBtn" data-action="cancel-reply"${state.replyTo ? '' : ' hidden'}>取消回复</button>
          <button class="primary-btn" type="submit">发送</button>
        </form>` : `<p class="hint" style="padding:10px 0">登录后才能发表评论。<a class="link-btn" href="#/login">去登录</a></p>`}
        <div class="comments" id="commentList" style="margin-top:6px">${commentHtmlAll}</div>
      </section>
    </div>
  </div>`;
}

async function likeVideo(button) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  if (button.classList.contains('liked')) {
    toast('已经点过赞了（后端接口幂等）');
    return;
  }
  button.disabled = true;
  try {
    const data = await api(`/api/videos/${button.dataset.id}/like`, { method: 'POST' });
    button.classList.add('liked');
    const counter = button.querySelector('[data-like-count]');
    if (counter && data && typeof data.like_count === 'number') {
      counter.dataset.raw = String(data.like_count);
      counter.textContent = fmtCount(data.like_count);
    }
    toast('点赞成功', 'ok');
  } catch (error) {
    toast('点赞失败：' + error.message, 'err');
  } finally {
    button.disabled = false;
  }
}

async function followUser(button) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  const followee = Number(button.dataset.id);
  if (!followee) return;
  if (followee === meId()) {
    toast('不能关注自己');
    return;
  }
  button.disabled = true;
  try {
    await api(`/api/users/${meId()}/follow?followee_id=${followee}`, { method: 'POST' });
    button.textContent = '已关注';
    button.classList.add('done');
    toast('关注成功', 'ok');
  } catch (error) {
    toast('关注失败：' + error.message, 'err');
  } finally {
    button.disabled = false;
  }
}

async function toggleFavorite(button) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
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

function shareVideo(id) {
  const url = `${location.origin}${location.pathname}#/video/${id}`;
  if (navigator.clipboard && navigator.clipboard.writeText) {
    navigator.clipboard.writeText(url).then(
      () => toast('链接已复制', 'ok'),
      () => toast(url),
    );
  } else {
    toast(url);
  }
}

/* 回复态与输入框联动：更新 placeholder / 取消按钮，并滚动聚焦到输入框。 */
function syncReplyComposer(focus) {
  const input = $('#commentInput');
  if (!input) return;
  input.placeholder = state.replyTo ? `回复 @${state.replyUser}` : '说点什么…';
  const cancel = $('#cancelReplyBtn');
  if (cancel) cancel.hidden = !state.replyTo;
  if (focus) {
    input.scrollIntoView({ block: 'center', behavior: 'smooth' });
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
  const content = input.value.trim();
  if (!content) { toast('评论不能为空', 'err'); return; }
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
    const newId = data && data.comment ? Number(data.comment.id) : 0;
    state.replyTo = 0;
    state.replyUser = '';
    syncReplyComposer(false);
    toast(data.deduplicated ? '60 秒内重复评论已去重' : '评论成功', 'ok');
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
  const isMe = Boolean(AUTH.user) && id === meId();
  const [user, stats] = await Promise.all([
    api(`/api/users/${id}`),
    api(`/api/users/${id}/stats`),
    ensureUsers().catch(() => null),
  ]);
  let works = [];
  if (state.profileTab === 'favorites' && isMe && AUTH.token) {
    const data = await api('/api/users/me/favorites?limit=60');
    works = data.items || [];
  } else {
    const videos = await ensureAllVideos();
    works = videos.filter((video) => video.author_id === id);
  }
  const grid = works.map((video) => `<a class="work" href="#/video/${video.id}" aria-label="${esc(video.title)}">
      <img src="${esc(asset(video.cover))}" alt="${esc(video.title)}" loading="lazy" onerror="this.style.opacity=0">
      <span class="work-like">♥ ${fmtCount(video.like_count)}</span>
    </a>`).join('');

  const editForm = isMe && state.editingProfile ? `<form class="edit-form" id="editProfileForm">
      <label>昵称 <input id="editNickname" maxlength="20" value="${esc(user.nickname)}"></label>
      <label>头像地址 <input id="editAvatar" maxlength="300" value="${esc(user.avatar)}" placeholder="media/avatars/u01.png"></label>
      <label>简介 <textarea id="editBio" maxlength="200" rows="3">${esc(user.bio)}</textarea></label>
      <div class="form-actions"><button class="primary-btn" type="submit">保存</button>
        <button class="ghost-btn" type="button" data-action="edit-cancel">取消</button></div>
    </form>` : '';

  const tabs = `<div class="seg profile-seg">
      <button class="${state.profileTab === 'works' ? 'active' : ''}" type="button" data-action="profile-tab" data-tab="works">作品 ${state.profileTab === 'works' ? works.length : ''}</button>
      ${isMe ? `<button class="${state.profileTab === 'favorites' ? 'active' : ''}" type="button" data-action="profile-tab" data-tab="favorites">收藏 ${state.profileTab === 'favorites' ? works.length : ''}</button>` : ''}
    </div>`;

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
      <div class="profile-stat"><b>${works.length}</b><span>${state.profileTab === 'favorites' ? '收藏' : '作品'}</span></div>
      <div class="profile-stat"><b>${fmtCount(stats.likes)}</b><span>获赞</span></div>
      <div class="profile-stat"><b>${fmtCount(stats.followers)}</b><span>粉丝</span></div>
      <div class="profile-stat"><b>${fmtCount(stats.following)}</b><span>关注</span></div>
    </div>
    <div class="profile-actions">
      ${isMe
        ? `<button class="ghost-btn" type="button" data-action="edit-profile">编辑资料</button>
           <button class="ghost-btn" type="button" data-action="logout">退出登录</button>`
        : `<button class="primary-btn" type="button" data-action="follow" data-id="${id}">关注</button>`}
      <button class="ghost-btn" type="button" data-action="profile-share" data-id="${id}">分享主页</button>
    </div>
    ${tabs}
    ${works.length
      ? `<div class="works-grid">${grid}</div>`
      : emptyView('作', state.profileTab === 'favorites' ? '还没有收藏' : '还没有作品',
          state.profileTab === 'favorites' ? '在视频详情页点「收藏」，就会出现在这里。' : '这个账号还没有发布视频。', '')}`;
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

/* ---------------- 搜索 ---------------- */

function matchVideo(video, query) {
  const q = query.trim().toLowerCase().replace(/^#/, '');
  if (!q) return true;
  const fields = [video.title, video.description, video.author, ...(video.tags || [])];
  return fields.some((field) => String(field || '').toLowerCase().includes(q));
}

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

function searchResultsHtml(query, items) {
  if (!items.length) {
    return emptyView('搜', '没有找到相关视频', `没有标题/作者/标签匹配 “${esc(query)}” 的视频，换个关键词试试。`,
      '<button class="primary-btn" type="button" data-action="search-clear">清空搜索</button>');
  }
  return `<div class="page-head" style="padding-top:8px"><div><h1 style="font-size:16px">搜索结果</h1>
      <p>“${esc(query)}” · ${items.length} 条</p></div></div>
    <div class="search-results">${items.map(resultCard).join('')}</div>`;
}

function searchDefaultHtml(tags, videos) {
  const chips = tags.map((tag) => `<button class="chip" type="button" data-action="search-tag" data-tag="${esc(tag.name)}">
      #${esc(tag.name)}<b>${tag.video_count}</b></button>`).join('');
  return `<h2 class="section-title">热门标签</h2>
    <div class="tag-cloud">${chips || '<span class="hint">标签库为空</span>'}</div>
    <h2 class="section-title">随便看看</h2>
    <div class="search-results">${videos.slice(0, 6).map(resultCard).join('')}</div>`;
}

function runSearch(query, updateHash = false) {
  const q = String(query || '').trim();
  const body = $('#searchBody');
  if (!body) return;
  const videos = state.allVideos || [];
  const results = q ? videos.filter((video) => matchVideo(video, q)) : [];
  body.innerHTML = q
    ? searchResultsHtml(q, results)
    : searchDefaultHtml((state.tags || []).slice(0, 16), videos);
  if (updateHash) {
    history.replaceState(null, '', `#/search?q=${encodeURIComponent(q)}`);
  }
}

async function searchPage(route) {
  const query = (route.query.get('q') || '').trim();
  const [tags, videos] = await Promise.all([
    ensureTags(),
    ensureAllVideos(),
    ensureUsers().catch(() => null),
  ]);
  const results = query ? videos.filter((video) => matchVideo(video, query)) : [];
  return `<div class="search-bar">
      <input id="searchInput" type="search" value="${esc(query)}" placeholder="搜索视频 / 作者 / 标签" autocomplete="off" enterkeyhint="search">
      <button type="button" data-action="search-submit">搜索</button>
    </div>
    <div id="searchBody">${query
      ? searchResultsHtml(query, results)
      : searchDefaultHtml(tags.slice(0, 16), videos)}</div>`;
}

/* ---------------- 消息 ---------------- */

const NOTIFY_META = {
  like: { icon: '♥', label: '赞' },
  comment: { icon: '评', label: '评论' },
  reply: { icon: '回', label: '回复' },
  follow: { icon: '关', label: '关注' },
  system: { icon: '系', label: '系统' },
  review: { icon: '审', label: '审核' },
};

function notificationItemsHtml(items) {
  if (!items.length) {
    return emptyView('信', '暂无通知', '有人点赞、评论或关注你时，会出现在这里。', '');
  }
  return `<div class="notif-list">${items.map((item) => {
    const meta = NOTIFY_META[item.type] || { icon: '•', label: item.type };
    return `<article class="notif${item.is_read ? '' : ' unread'}" data-action="read-notification" data-id="${item.id}">
      <span class="notif-icon ${esc(item.type)}">${meta.icon}</span>
      <div class="notif-body"><p>${esc(item.content || meta.label)}</p><time>${timeAgo(item.created_at)}</time></div>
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

async function messagesPage() {
  if (!AUTH.token) return loginPrompt('登录后查看通知');
  const data = await api(`/api/notifications?limit=50`);
  state.notifications = data.items || [];
  updateUnreadBadge(data.unread);
  return `<div class="page-head"><div><h1>消息</h1><p>@${esc(AUTH.user ? AUTH.user.username : 'user')} 的通知</p></div>
      <span class="count">未读 ${data.unread}</span></div>
    <div class="seg" id="msgSeg">
      <button class="active" type="button" data-action="msg-filter" data-filter="all">全部</button>
      <button type="button" data-action="msg-filter" data-filter="unread">未读 ${data.unread}</button>
      <button type="button" data-action="mark-read">全部已读</button>
    </div>
    <div id="notifList">${notificationItemsHtml(state.notifications)}</div>`;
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

async function markNotificationRead(id) {
  if (!AUTH.token) return;
  try {
    const data = await api(`/api/notifications/${id}/read`, { method: 'POST' });
    const item = state.notifications.find((entry) => Number(entry.id) === Number(id));
    if (item) item.is_read = true;
    updateUnreadBadge(data.unread);
    const count = $('.page-head .count');
    if (count) count.textContent = `未读 ${data.unread}`;
    const segUnread = document.querySelector('[data-filter="unread"]');
    if (segUnread) segUnread.textContent = `未读 ${data.unread}`;
    const node = document.querySelector(`[data-action="read-notification"][data-id="${id}"]`);
    if (node) {
      node.classList.remove('unread');
      node.querySelector('.unread-dot')?.remove();
    }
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

/* ---------------- 登录 / 注册 ---------------- */

function authPage() {
  const register = state.authMode === 'register';
  return `<div class="auth-card">
    <h1>${register ? '注册抖音账号' : '登录抖音'}</h1>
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
    toast(register ? '注册成功，已自动登录' : '登录成功', 'ok');
    location.hash = '#/feed';
    await render();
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
  toast('已退出登录', 'ok');
  location.hash = '#/feed';
  await render();
}

/* ---------------- 发布 ---------------- */

async function publishPage() {
  const tags = await ensureTags();
  state.publishTags = tags;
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
        <span>MP4 / MOV · ≤ 30 MB · 上传后由 ffmpeg 转码与抽帧</span>
        <video class="preview-video" id="previewVideo" controls hidden playsinline></video>
      </div>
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
        <label>标签 <small>1–5 个</small></label>
        <div class="tag-picker" id="tagPicker">
          ${tags.slice(0, 18).map((tag) => `<label>
            <input type="checkbox" value="${esc(tag.name)}" data-tag> #${esc(tag.name)}
          </label>`).join('')}
        </div>
      </div>
      <div class="notice" id="publishNotice">上传会写入草稿；成功后可点「发布到 Feed」。</div>
      <div class="form-actions">
        <button class="primary-btn" type="submit" id="publishSubmit" ${AUTH.token ? '' : 'disabled'}>上传并保存草稿</button>
        <button class="ghost-btn" type="button" data-action="publish-video" id="publishToFeed"
          ${state.publishVideoId ? '' : 'hidden'} data-id="${state.publishVideoId}">发布到 Feed</button>
        <button class="ghost-btn" type="button" data-action="reset-publish">重新选择</button>
      </div>
    </form>`;
}

function handlePublishFile(file) {
  if (!file) return;
  state.publishFile = file;
  const notice = $('#publishNotice');
  if (!file.type.startsWith('video/')) {
    if (notice) { notice.className = 'notice err'; notice.textContent = '请选择视频文件（video/*）。'; }
    return;
  }
  if (file.size > 30 * 1024 * 1024) {
    if (notice) { notice.className = 'notice err'; notice.textContent = '文件超过 30 MB，请压缩后再试。'; }
    return;
  }
  const preview = $('#previewVideo');
  if (preview) {
    if (preview.dataset.url) URL.revokeObjectURL(preview.dataset.url);
    const url = URL.createObjectURL(file);
    preview.src = url;
    preview.dataset.url = url;
    preview.hidden = false;
  }
  if (notice) {
    notice.className = 'notice ok';
    notice.textContent = `已选择：${file.name} · ${(file.size / 1024 / 1024).toFixed(1)} MB（点击“上传并保存草稿”开始上传）`;
  }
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
        : `上传成功：视频 #${result.video.id} 已存为草稿${result.transcoded ? '，已转码并抽帧' : '（转码待处理）'}。点击“发布到 Feed”上线。`;
    }
    const publishBtn = $('#publishToFeed');
    if (publishBtn) { publishBtn.hidden = false; publishBtn.dataset.id = String(state.publishVideoId); }
    toast('上传成功，已保存草稿', 'ok');
  } catch (error) {
    if (notice) { notice.className = 'notice err'; notice.textContent = '上传失败：' + error.message; }
    toast('上传失败：' + error.message, 'err');
  } finally {
    if (button) { button.disabled = false; button.textContent = '上传并保存草稿'; }
  }
}

async function publishVideo(id) {
  if (!AUTH.token) { toast('请先登录'); location.hash = '#/login'; return; }
  if (!id) return;
  try {
    const data = await api(`/api/videos/${id}/publish`, { method: 'POST' });
    state.allVideos = null;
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
  }));
  $('#publishForm')?.addEventListener('submit', (event) => {
    event.preventDefault();
    uploadVideo(event.target);
  });
}

/* ---------------- 路由与渲染 ---------------- */

function parseRoute() {
  const raw = location.hash.replace(/^#\/?/, '') || 'feed';
  const [pathPart, queryPart = ''] = raw.split('?');
  const segments = pathPart.split('/').filter(Boolean);
  const query = new URLSearchParams(queryPart);
  const name = segments[0] || 'feed';
  if (name === 'video' && segments[1]) return { name: 'video', id: Number(segments[1]), query };
  if (name === 'profile') return { name: 'profile', id: Number(segments[1] || meId()), query };
  if (['feed', 'search', 'publish', 'messages', 'login'].includes(name)) return { name, query };
  return { name: 'feed', query };
}

function setActiveTab(name) {
  const map = { feed: 'feed', video: 'feed', search: 'search', publish: 'publish', messages: 'messages', profile: 'profile' };
  document.querySelectorAll('.tab').forEach((tab) => {
    tab.classList.toggle('active', tab.dataset.tab === map[name]);
  });
}

async function render() {
  const route = parseRoute();
  state.route = route;
  if (route.name !== 'video' || Number(route.id) !== Number(state.replyVideoId)) {
    state.replyTo = 0;
    state.replyUser = '';
  }
  state.replyVideoId = route.name === 'video' ? Number(route.id) : 0;
  setActiveTab(route.name);
  state.feedObserver?.disconnect();
  const token = ++state.renderToken;
  const view = $('#view');
  view.innerHTML = loadingView(route);
  window.scrollTo(0, 0);
  try {
    let html;
    if (route.name === 'video') html = await videoPage(route);
    else if (route.name === 'profile') html = await profilePage(route);
    else if (route.name === 'search') html = await searchPage(route);
    else if (route.name === 'messages') html = await messagesPage();
    else if (route.name === 'publish') html = await publishPage();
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

function afterRender(route) {
  if (route.name === 'feed') setupFeedObserver();
  if (route.name === 'video') {
    const player = $('#player');
    const wrap = $('#playerWrap');
    if (player && wrap) {
      player.addEventListener('error', () => wrap.classList.add('failed'));
      const source = player.querySelector('source');
      if (source) source.addEventListener('error', () => wrap.classList.add('failed'));
    }
    $('#commentForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      submitComment(event.target);
    });
  }
  if (route.name === 'login') {
    $('#authForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      submitAuth(event.target);
    });
  }
  if (route.name === 'profile') {
    $('#editProfileForm')?.addEventListener('submit', (event) => {
      event.preventDefault();
      saveProfile(event.target);
    });
  }
  if (route.name === 'search') {
    const input = $('#searchInput');
    if (!input) return;
    let timer = 0;
    input.addEventListener('input', () => {
      clearTimeout(timer);
      timer = window.setTimeout(() => runSearch(input.value, false), 160);
    });
    input.addEventListener('keydown', (event) => {
      if (event.key === 'Enter') {
        event.preventDefault();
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
    case 'search-submit': {
      const input = $('#searchInput');
      if (input) runSearch(input.value, true);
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
      markNotificationRead(trigger.dataset.id);
      break;
    case 'mark-read':
      markAllRead();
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
    case 'reset-publish':
      state.publishFile = null;
      state.publishVideoId = 0;
      state.publishKey = '';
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
    default:
      break;
  }
});

window.addEventListener('hashchange', render);
$('#refreshBtn')?.addEventListener('click', () => { render(); refreshHealth(); });
$('#apiStatus')?.addEventListener('click', refreshHealth);

async function bootstrap() {
  await restoreAuth();
  await render();
  refreshHealth();
  refreshUnread();
}

bootstrap();
