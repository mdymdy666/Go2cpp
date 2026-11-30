'use strict';

/* Go2Cpp 抖音演示前端：无框架、hash 路由、移动端优先。
   数据全部来自 127.0.0.1:30080 的真实种子数据（30 用户 / 60 视频 / 101 通知）。
   每个页面都有 loading（骨架屏）/ empty（空态）/ error（重试）三态。 */

const $ = (selector, root = document) => root.querySelector(selector);
const USER_ID = 1;
const PAGE_SIZE = 8;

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
};

class ApiError extends Error {
  constructor(status, message, payload) {
    super(message);
    this.name = 'ApiError';
    this.status = status;
    this.payload = payload;
  }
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
  const controller = new AbortController();
  const timer = window.setTimeout(() => controller.abort(), 9000);
  try {
    const response = await fetch(path, {
      cache: 'no-store',
      headers: { Accept: 'application/json' },
      ...options,
      signal: controller.signal,
    });
    const text = await response.text();
    let payload = null;
    try { payload = text ? JSON.parse(text) : null; } catch { payload = null; }
    if (!response.ok) {
      const detail = payload && (payload.error || payload.detail);
      throw new ApiError(response.status, detail || `HTTP ${response.status}`, payload);
    }
    return payload;
  } catch (error) {
    if (error.name === 'AbortError') throw new ApiError(0, '请求超时（9s）');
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

function commentHtml(comment) {
  const reply = Number(comment.parent_id) > 0;
  return `<article class="comment${reply ? ' reply' : ''}">
    ${avatar(comment.user, '')}
    <div class="comment-body">
      <div class="comment-top"><b>${esc(comment.user)}</b><time>${timeAgo(comment.created_at)}</time></div>
      <p>${esc(comment.content)}</p>
    </div>
  </article>`;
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
  const commentHtmlAll = commentItems.length
    ? commentItems.map(commentHtml).join('')
    : '<p class="hint" style="padding:14px 0">还没有评论，来抢沙发。</p>';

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
        ${video.author_id === USER_ID ? '' : `<button class="ghost-btn" type="button" data-action="follow" data-id="${video.author_id}">关注</button>`}
      </div>
      <h1 class="detail-title">${esc(video.title)}</h1>
      <p class="detail-desc">${esc(video.description)}</p>
      <div class="tags">${tags}</div>
      <div class="stat-row">
        <span><b>${fmtCount(video.play_count)}</b>播放</span>
        <span><b>${fmtCount(video.like_count)}</b>点赞</span>
        <span><b>${fmtCount(video.comment_count)}</b>评论</span>
        <span><b>${fmtCount(video.favorite_count)}</b>收藏</span>
      </div>
      <div class="action-row">
        <button class="action-btn" type="button" data-action="like" data-id="${video.id}">
          ♥ <span data-like-count data-raw="${video.like_count}">${fmtCount(video.like_count)}</span>
        </button>
        <button class="action-btn" type="button" data-action="focus-comment">评论 ${commentItems.length}</button>
        <button class="action-btn" type="button" data-action="favorite" data-id="${video.id}">☆ 收藏</button>
        <button class="action-btn" type="button" data-action="share" data-id="${video.id}">↗ 分享</button>
      </div>
      <section>
        <h2 class="section-title" style="margin:16px 0 10px">评论 ${commentItems.length}</h2>
        <form class="comment-form" id="commentForm">
          <input id="commentInput" type="text" maxlength="120" placeholder="说点什么…（演示模式）" autocomplete="off">
          <button class="primary-btn" type="submit">发送</button>
        </form>
        <div class="comments" style="margin-top:6px">${commentHtmlAll}</div>
      </section>
    </div>
  </div>`;
}

async function likeVideo(button) {
  if (button.classList.contains('liked')) {
    toast('已经点过赞了（后端接口幂等）');
    return;
  }
  button.disabled = true;
  try {
    const data = await api(`/api/videos/${button.dataset.id}/like?user_id=${USER_ID}`, { method: 'POST' });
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
  const followee = Number(button.dataset.id);
  if (!followee) return;
  if (followee === USER_ID) {
    toast('不能关注自己');
    return;
  }
  button.disabled = true;
  try {
    await api(`/api/users/${USER_ID}/follow?followee_id=${followee}`, { method: 'POST' });
    button.textContent = '已关注';
    button.classList.add('done');
    toast('关注成功', 'ok');
  } catch (error) {
    toast('关注失败：' + error.message, 'err');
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

/* ---------------- 个人主页 ---------------- */

async function profilePage(route) {
  const id = Number(route.id) || USER_ID;
  const [user, stats, videos] = await Promise.all([
    api(`/api/users/${id}`),
    api(`/api/users/${id}/stats`),
    ensureAllVideos(),
  ]);
  const works = videos.filter((video) => video.author_id === id);
  const isMe = id === USER_ID;
  const grid = works.map((video) => `<a class="work" href="#/video/${video.id}" aria-label="${esc(video.title)}">
      <img src="${esc(asset(video.cover))}" alt="${esc(video.title)}" loading="lazy" onerror="this.style.opacity=0">
      <span class="work-like">♥ ${fmtCount(video.like_count)}</span>
    </a>`).join('');

  return `<div class="profile-head">
      ${avatar(user.nickname, asset(user.avatar))}
      <div class="profile-info">
        <h1>${esc(user.nickname)}</h1>
        <p class="handle">@${esc(user.username)} · ${esc(user.status === 'active' ? '正常' : user.status)}</p>
        <p class="bio">${esc(user.bio || '这个人很懒，什么都没写。')}</p>
      </div>
    </div>
    <div class="profile-stats">
      <div class="profile-stat"><b>${works.length}</b><span>作品</span></div>
      <div class="profile-stat"><b>${fmtCount(stats.likes)}</b><span>获赞</span></div>
      <div class="profile-stat"><b>${fmtCount(stats.followers)}</b><span>粉丝</span></div>
      <div class="profile-stat"><b>${fmtCount(stats.following)}</b><span>关注</span></div>
    </div>
    <div class="profile-actions">
      ${isMe
        ? '<button class="ghost-btn" type="button" data-action="edit-profile">编辑资料</button>'
        : `<button class="primary-btn" type="button" data-action="follow" data-id="${id}">关注</button>`}
      <button class="ghost-btn" type="button" data-action="profile-share" data-id="${id}">分享主页</button>
    </div>
    <h2 class="section-title">作品 ${works.length}</h2>
    ${works.length
      ? `<div class="works-grid">${grid}</div>`
      : emptyView('作', '还没有作品', '这个账号还没有发布视频。', '')}`;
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
    return `<article class="notif${item.is_read ? '' : ' unread'}">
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
  const data = await api(`/api/notifications?user_id=${USER_ID}&limit=50`);
  state.notifications = data.items || [];
  updateUnreadBadge(data.unread);
  return `<div class="page-head"><div><h1>消息</h1><p>@${esc((state.users && state.users.get(USER_ID)?.username) || 'user01')} 的通知</p></div>
      <span class="count">未读 ${data.unread}</span></div>
    <div class="seg" id="msgSeg">
      <button class="active" type="button" data-action="msg-filter" data-filter="all">全部</button>
      <button type="button" data-action="msg-filter" data-filter="unread">未读 ${data.unread}</button>
      <button type="button" data-action="mark-read">全部已读</button>
    </div>
    <div id="notifList">${notificationItemsHtml(state.notifications)}</div>`;
}

async function refreshUnread() {
  try {
    const data = await api(`/api/notifications?user_id=${USER_ID}&limit=1`);
    updateUnreadBadge(data.unread);
  } catch {
    updateUnreadBadge(0);
  }
}

/* ---------------- 发布 ---------------- */

async function publishPage() {
  const tags = await ensureTags();
  state.publishTags = tags;
  const picker = tags.slice(0, 18).map((tag) => `<label>
      <input type="checkbox" value="${esc(tag.name)}" data-tag> #${esc(tag.name)}
    </label>`).join('');
  return `${pageHead('发布视频', '表单校验可用 · 上传/转码接口下一轮接入')}
    <form class="publish-form" id="publishForm" novalidate>
      <div class="dropzone" id="dropzone" role="button" tabindex="0" aria-label="选择视频文件">
        <input id="fileInput" type="file" accept="video/mp4,video/quicktime,video/*">
        <span class="dz-icon">↑</span>
        <b>点击或拖入视频</b>
        <span>MP4 / MOV · ≤ 200 MB · 演示模式不上传</span>
        <video class="preview-video" id="previewVideo" controls hidden playsinline></video>
      </div>
      <div class="field">
        <label for="titleInput">标题 <small>2–30 字</small></label>
        <input id="titleInput" type="text" maxlength="30" placeholder="给视频起个标题" autocomplete="off">
        <span class="counter" id="titleCounter">0/30</span>
      </div>
      <div class="field">
        <label for="descInput">简介 <small>选填 · ≤120 字</small></label>
        <textarea id="descInput" rows="3" maxlength="120" placeholder="补充说明、拍摄地点…"></textarea>
      </div>
      <div class="field">
        <label>标签 <small>最多 5 个</small></label>
        <div class="tag-picker" id="tagPicker">${picker}</div>
      </div>
      <div class="notice" id="publishNotice">演示模式：本轮只做 UI 与校验；POST /api/videos 上传接口尚未接线。</div>
      <button class="primary-btn" type="submit" id="publishSubmit">发布（演示）</button>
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
  if (file.size > 200 * 1024 * 1024) {
    if (notice) { notice.className = 'notice err'; notice.textContent = '文件超过 200 MB，请压缩后再试。'; }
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
    notice.textContent = `已选择：${file.name} · ${(file.size / 1024 / 1024).toFixed(1)} MB（本地预览，未上传）`;
  }
}

function validatePublish() {
  const notice = $('#publishNotice');
  const title = ($('#titleInput')?.value || '').trim();
  const tags = $$('#tagPicker input:checked');
  const file = state.publishFile;
  const fail = (message, field) => {
    if (field) field.classList.add('invalid');
    if (notice) { notice.className = 'notice err'; notice.textContent = message; }
    toast(message, 'err');
    return false;
  };
  if (!file) return fail('请先选择视频文件。', $('#dropzone'));
  if (title.length < 2 || title.length > 30) return fail('标题需要 2–30 个字符。', $('#titleInput'));
  if (tags.length === 0) return fail('至少选择 1 个标签。', $('#tagPicker'));
  if (tags.length > 5) return fail('最多选择 5 个标签。', $('#tagPicker'));
  return true;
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
    if (titleCounter) titleCounter.textContent = `${titleInput.value.length}/30`;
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
    if (!validatePublish()) return;
    const notice = $('#publishNotice');
    if (notice) {
      notice.className = 'notice ok';
      notice.textContent = '校验通过（演示模式）：标题/文件/标签均合法；上传与转码接口尚未接线，未产生任何服务端写入。';
    }
    toast('校验通过 · 演示模式不会上传', 'ok');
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
  if (name === 'profile') return { name: 'profile', id: Number(segments[1] || USER_ID), query };
  if (['feed', 'search', 'publish', 'messages'].includes(name)) return { name, query };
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
      toast('演示模式：评论发布接口尚未接线（GET 评论列表是真实数据）');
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
      toast('演示模式：收藏接口将在下一轮接入');
      break;
    case 'share':
      shareVideo(trigger.dataset.id);
      break;
    case 'focus-comment': {
      const input = $('#commentInput');
      if (input) input.focus();
      break;
    }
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
    case 'mark-read':
      toast('演示模式：通知已读接口尚未接线');
      break;
    case 'edit-profile':
      toast('演示模式：资料编辑接口将在下一轮接入');
      break;
    case 'profile-share':
      toast(location.origin + location.pathname + '#/profile/' + trigger.dataset.id);
      break;
    default:
      break;
  }
});

const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));

window.addEventListener('hashchange', render);
$('#refreshBtn')?.addEventListener('click', () => { render(); refreshHealth(); });
$('#apiStatus')?.addEventListener('click', refreshHealth);

render();
refreshHealth();
refreshUnread();
