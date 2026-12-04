'use strict';

/* 抖音「竖屏模式（手机版）」——纯前端独立覆盖层。
   目标：像真正的抖音 App 一样全屏上下刷，每屏一个视频；
   入口在设置页「竖屏模式（手机版）」开关，localStorage 持久化
   （douyin_ui_mode = portrait | desktop，缺省桌面版，不影响现有布局）。
   依赖：只复用现有 API（/api/feed、/api/videos/:id/like、/api/videos/:id/comments、
   /api/videos/:id/favorite、/api/users/:id/follow），不改后端、不改数据库。
   桌面版保持原样：本文件只在 #dyPortrait 内工作，所有样式以 .dy- 前缀限定。 */

(() => {
  const MODE_KEY = 'douyin_ui_mode';
  const FEED_LIMIT = 8;
  const TAB_RECOMMEND = 'recommend';
  const TAB_FOLLOWING = 'following';

  const S = {
    root: null,
    frame: null,
    feed: null,
    status: null,
    toastEl: null,
    drawer: null,
    drawerTitle: null,
    commentList: null,
    mask: null,
    muted: true,
    items: [],
    ids: new Set(),
    users: new Map(),
    tab: TAB_RECOMMEND,
    active: -1,
    cursor: 0,
    hasMore: true,
    loading: false,
    comments: [],
    drawerIndex: -1,
    me: null,
    mePromise: null,
    tapTimer: 0,
    suppressClickUntil: 0,
    lastTapAt: 0,
    lastTapX: 0,
    lastTapY: 0,
    lastTapSlide: null,
    wheelLock: 0,
    scrollRaf: 0,
    toastTimer: 0,
    resizeTimer: 0,
    pollTimer: 0,
  };

  /* ---------------- 基础工具（与桌面版同名但互不依赖） ---------------- */

  const $ = (selector, root = document) => root.querySelector(selector);
  const $$ = (selector, root = document) => Array.from(root.querySelectorAll(selector));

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

  function token() {
    try { return sessionStorage.getItem('douyin_token') || ''; } catch (error) { return ''; }
  }

  class PortraitApiError extends Error {
    constructor(status, message) {
      super(message);
      this.name = 'PortraitApiError';
      this.status = status;
    }
  }

  async function api(path, options = {}) {
    const { allow401 = false, ...init } = options;
    const controller = new AbortController();
    const timer = window.setTimeout(() => controller.abort(), 20000);
    const headers = { Accept: 'application/json', ...(init.headers || {}) };
    const auth = token();
    if (auth) headers.Authorization = `Bearer ${auth}`;
    try {
      const response = await fetch(path, { cache: 'no-store', ...init, headers, signal: controller.signal });
      const text = await response.text();
      let payload = null;
      try { payload = text ? JSON.parse(text) : null; } catch (error) { payload = null; }
      if (!response.ok) {
        const detail = payload && (payload.detail || payload.error);
        throw new PortraitApiError(response.status, detail || `HTTP ${response.status}`);
      }
      return payload;
    } catch (error) {
      if (error.name === 'AbortError') throw new PortraitApiError(0, '请求超时（20s）');
      if (error instanceof PortraitApiError) throw error;
      throw new PortraitApiError(0, '网络连接不可用');
    } finally {
      clearTimeout(timer);
    }
  }

  async function ensureUsers() {
    if (S.users.size) return S.users;
    try {
      const data = await api('/api/users?limit=30');
      S.users = new Map((data.items || []).map((user) => [Number(user.id), user]));
    } catch (error) {
      S.users = new Map();
    }
    return S.users;
  }

  async function ensureMe() {
    if (S.me !== null) return S.me;
    if (!token()) { S.me = 0; return 0; }
    if (!S.mePromise) {
      S.mePromise = api('/api/auth/me', { allow401: true })
        .then((user) => Number(user && user.id) || 0)
        .catch(() => 0)
        .then((id) => { S.me = id; return id; });
    }
    return S.mePromise;
  }

  /* ---------------- 模式与路由 ---------------- */

  function readMode() {
    try { return localStorage.getItem(MODE_KEY) === 'portrait' ? 'portrait' : 'desktop'; }
    catch (error) { return 'desktop'; }
  }

  function currentRoute() {
    const raw = (location.hash || '').replace(/^#\/?/, '') || 'feed';
    return raw.split('?')[0].split('/')[0] || 'feed';
  }

  function isOpen() {
    return Boolean(S.root);
  }

  function setMode(next) {
    const value = next === 'portrait' ? 'portrait' : 'desktop';
    try { localStorage.setItem(MODE_KEY, value); } catch (error) { /* 隐私模式忽略 */ }
    syncVisibility();
    window.dispatchEvent(new CustomEvent('douyin:ui-mode', { detail: { mode: value } }));
    return value;
  }

  /// 竖屏覆盖层只在 feed 路由出现；设置页/详情页仍走桌面版（设置里才能切回来）。
  function syncVisibility() {
    if (readMode() !== 'portrait') { close(); return; }
    if (currentRoute() === 'feed') open();
    else close();
  }

  /* ---------------- 覆盖层骨架 ---------------- */

  const ICON_MUTE = `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M4 9v6h4l5 4V5L8 9z"/><path d="m17 9 4 6M21 9l-4 6"/></svg>`;
  const ICON_SOUND = `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M4 9v6h4l5 4V5L8 9z"/><path d="M17 8.5a5 5 0 0 1 0 7M19.5 6a8.5 8.5 0 0 1 0 12"/></svg>`;
  const ICON_GEAR = `<svg viewBox="0 0 24 24" aria-hidden="true"><circle cx="12" cy="12" r="3.2"/><path d="M19.4 15a1.7 1.7 0 0 0 .34 1.88l.06.06-2.86 2.86-.06-.06A1.7 1.7 0 0 0 15 19.4a1.7 1.7 0 0 0-1 .6 1.7 1.7 0 0 0-.4 1.1V21H9.5v-.1A1.7 1.7 0 0 0 8.4 19.4a1.7 1.7 0 0 0-1.88.34l-.06.06-2.86-2.86.06-.06A1.7 1.7 0 0 0 4 15a1.7 1.7 0 0 0-.6-1 1.7 1.7 0 0 0-1.1-.4H2V9.5h.3A1.7 1.7 0 0 0 4 8.4a1.7 1.7 0 0 0-.34-1.88l-.06-.06 2.86-2.86.06.06A1.7 1.7 0 0 0 8.4 4a1.7 1.7 0 0 0 1-.6 1.7 1.7 0 0 0 .4-1.1V2h4.1v.3A1.7 1.7 0 0 0 15 4a1.7 1.7 0 0 0 1.88-.34l.06-.06 2.86 2.86-.06.06A1.7 1.7 0 0 0 19.4 8.4c.14.4.36.75.66 1 .3.26.7.4 1.1.4h.34v4.1h-.3a1.7 1.7 0 0 0-1.1.4 1.7 1.7 0 0 0-.7.7z"/></svg>`;
  const ICON_CLOSE = `×`;

  function mount() {
    const root = document.createElement('div');
    root.className = 'dy-portrait';
    root.id = 'dyPortrait';
    root.setAttribute('role', 'application');
    root.setAttribute('aria-label', '抖音竖屏模式');
    root.innerHTML = `
      <div class="dy-frame" id="dyFrame">
        <div class="dy-feed" id="dyFeed" aria-live="polite"></div>

        <div class="dy-status" id="dyStatus" hidden></div>

        <div class="dy-topbar">
          <div class="dy-tabs" role="tablist" aria-label="推荐流">
            <button class="dy-tab" type="button" role="tab" data-dy="tab" data-tab="following" aria-selected="false">关注</button>
            <button class="dy-tab active" type="button" role="tab" data-dy="tab" data-tab="recommend" aria-selected="true">推荐</button>
          </div>
        </div>

        <div class="dy-top-actions">
          <button class="dy-icon-btn" id="dyMute" type="button" data-dy="mute" data-muted="true"
            title="开启声音" aria-label="开启声音">${ICON_MUTE}</button>
          <a class="dy-icon-btn" id="dySettings" href="#/settings" title="设置" aria-label="设置">${ICON_GEAR}</a>
        </div>

        <div class="dy-mask" id="dyMask" hidden></div>

        <div class="dy-drawer" id="dyComments" aria-hidden="true" role="dialog" aria-label="评论">
          <div class="dy-drawer-handle" aria-hidden="true"></div>
          <div class="dy-drawer-head">
            <span class="dy-drawer-title" id="dyDrawerTitle">评论</span>
            <button class="dy-drawer-close" type="button" data-dy="drawer-close" aria-label="关闭评论">${ICON_CLOSE}</button>
          </div>
          <div class="dy-comment-list" id="dyCommentList"></div>
          <form class="dy-drawer-foot" id="dyCommentForm" autocomplete="off">
            <input class="dy-comment-input" id="dyCommentInput" type="text" maxlength="200"
              placeholder="${token() ? '说点什么…' : '登录后参与评论'}" aria-label="评论内容">
            <button class="dy-comment-send" id="dyCommentSend" type="submit">发送</button>
          </form>
        </div>

        <div class="dy-toast" id="dyToast" role="status" aria-live="polite"></div>
      </div>`;

    document.body.appendChild(root);
    document.documentElement.classList.add('dy-portrait-on');

    S.root = root;
    S.frame = $('#dyFrame', root);
    S.feed = $('#dyFeed', root);
    S.status = $('#dyStatus', root);
    S.toastEl = $('#dyToast', root);
    S.drawer = $('#dyComments', root);
    S.drawerTitle = $('#dyDrawerTitle', root);
    S.commentList = $('#dyCommentList', root);
    S.mask = $('#dyMask', root);

    bindEvents();
  }

  function open() {
    if (S.root) return;
    S.me = null;
    S.mePromise = null;
    mount();
    loadFeed({ tab: TAB_RECOMMEND });
  }

  function close() {
    if (!S.root) return;
    const root = S.root;
    $$('.dy-video', root).forEach((video) => {
      try { video.pause(); video.removeAttribute('src'); video.load(); } catch (error) { /* 忽略 */ }
    });
    root.remove();
    document.documentElement.classList.remove('dy-portrait-on');
    clearTimeout(S.tapTimer);
    clearTimeout(S.toastTimer);
    clearTimeout(S.resizeTimer);
    if (S.scrollRaf) cancelAnimationFrame(S.scrollRaf);
    S.root = null;
    S.frame = null;
    S.feed = null;
    S.status = null;
    S.toastEl = null;
    S.drawer = null;
    S.drawerTitle = null;
    S.commentList = null;
    S.mask = null;
    S.items = [];
    S.ids = new Set();
    S.users = new Map();
    S.tab = TAB_RECOMMEND;
    S.active = -1;
    S.cursor = 0;
    S.hasMore = true;
    S.loading = false;
    S.comments = [];
    S.drawerIndex = -1;
    S.me = null;
    S.mePromise = null;
    S.tapTimer = 0;
    S.suppressClickUntil = 0;
    S.lastTapAt = 0;
    S.lastTapSlide = null;
    S.muted = true;
    S.wheelLock = 0;
    S.scrollRaf = 0;
  }

  /* ---------------- 状态 / 提示 ---------------- */

  function showStatus(text, retry = false, spinner = true) {
    if (!S.status) return;
    S.status.hidden = false;
    S.status.innerHTML = `<div>
      ${spinner ? '<div class="dy-spinner" aria-hidden="true"></div>' : ''}
      <div id="dyStatusText">${esc(text)}</div>
      ${retry ? '<button class="dy-retry" type="button" data-dy="retry">重试</button>' : ''}
    </div>`;
  }

  function hideStatus() {
    if (S.status) S.status.hidden = true;
  }

  function toast(message) {
    if (!S.toastEl) return;
    S.toastEl.textContent = message;
    S.toastEl.classList.add('is-show');
    clearTimeout(S.toastTimer);
    S.toastTimer = window.setTimeout(() => S.toastEl && S.toastEl.classList.remove('is-show'), 2200);
  }

  /* ---------------- Feed 数据与渲染 ---------------- */

  async function loadFeed({ tab = S.tab, append = false } = {}) {
    if (!S.root || S.loading) return;
    if (append && !S.hasMore) return;
    S.loading = true;
    if (!append) {
      S.tab = tab === TAB_FOLLOWING ? TAB_FOLLOWING : TAB_RECOMMEND;
      S.items = [];
      S.ids = new Set();
      S.active = -1;
      S.cursor = 0;
      S.hasMore = true;
      S.comments = [];
      S.drawerIndex = -1;
      if (S.feed) S.feed.innerHTML = '';
      paintTabs();
      showStatus(S.tab === TAB_FOLLOWING ? '加载关注内容…' : '加载推荐内容…');
    }
    const requestedTab = S.tab;
    try {
      await ensureUsers();
      const params = new URLSearchParams({ tab: requestedTab, limit: String(FEED_LIMIT) });
      if (append && S.cursor) params.set('cursor', String(S.cursor));
      const data = await api('/api/feed?' + params.toString());
      if (!S.root || S.tab !== requestedTab) return;
      const fresh = (data.items || []).filter((item) => !S.ids.has(Number(item.id)));
      for (const item of fresh) {
        S.items.push(item);
        S.ids.add(Number(item.id));
      }
      S.cursor = Number(data.next_cursor) || 0;
      S.hasMore = Boolean(data.has_more);
      const start = S.items.length - fresh.length;
      if (S.feed && fresh.length) {
        S.feed.insertAdjacentHTML('beforeend', fresh.map((item, i) => slideHtml(item, start + i)).join(''));
        bindSlides(start);
      }
      hideStatus();
      if (!append) {
        if (!S.items.length) {
          showStatus('这里还没有作品，去桌面版逛逛吧', true, false);
        } else {
          setActive(0, { force: true });
        }
      }
    } catch (error) {
      if (!S.root) return;
      if (requestedTab === TAB_FOLLOWING && error.status === 401) {
        toast('登录状态已失效，已切回推荐');
        S.tab = TAB_RECOMMEND;
        window.setTimeout(() => { if (S.root) loadFeed({ tab: TAB_RECOMMEND }); }, 0);
        return;
      }
      if (append) {
        toast('加载更多失败：' + error.message);
      } else {
        showStatus(`加载失败：${error.message}`, true);
      }
    } finally {
      S.loading = false;
    }
  }

  function slideHtml(item, index) {
    const user = S.users.get(Number(item.author_id));
    const name = (user && user.nickname) || item.author || '';
    const initial = esc(Array.from(String(name || '?'))[0] || '?');
    const avatarUrl = user && user.avatar ? asset(user.avatar) : '';
    const isMine = Boolean(S.me) && Number(item.author_id) === Number(S.me);
    const tags = (item.tags || []).slice(0, 5)
      .map((tag) => `<a class="dy-tag" href="#/topic/${encodeURIComponent(tag)}">#${esc(tag)}</a>`)
      .join('');
    const desc = [item.title, item.description]
      .filter((part, i, all) => part && all.indexOf(part) === i)
      .join(' ');
    const following = Boolean(item.author_following);
    return `<section class="dy-slide" data-index="${index}" data-video-id="${Number(item.id)}">
      <img class="dy-poster" src="${esc(asset(item.cover))}" alt="${esc(item.title || '视频封面')}" draggable="false">
      <video class="dy-video" muted playsinline webkit-playsinline loop preload="none"
        poster="${esc(asset(item.cover))}" data-src="${esc(asset(item.video))}"></video>
      <div class="dy-shade dy-shade-top" aria-hidden="true"></div>
      <div class="dy-shade dy-shade-bottom" aria-hidden="true"></div>
      <div class="dy-pause" aria-hidden="true">
        <svg viewBox="0 0 24 24"><path d="M8 5v14M16 5v14"/></svg>
      </div>

      <div class="dy-rail">
        <div class="dy-avatar-wrap">
          <a class="dy-avatar" href="#/profile/${Number(item.author_id)}" aria-label="打开 ${esc(name)} 的主页">
            <span>${initial}</span>
            ${avatarUrl ? `<img src="${esc(avatarUrl)}" alt="" loading="lazy" onerror="this.remove()">` : ''}
          </a>
          ${isMine ? '' : `<button class="dy-follow-plus${following ? ' is-following' : ''}" type="button"
            data-dy="follow" data-following="${following}" aria-label="${following ? '已关注' : '关注'} ${esc(name)}">${following ? '✓' : '＋'}</button>`}
        </div>

        <button class="dy-rail-btn dy-act-like${item.liked ? ' is-liked' : ''}" type="button" data-dy="like"
          data-liked="${Boolean(item.liked)}" data-raw="${Number(item.like_count) || 0}"
          aria-pressed="${Boolean(item.liked)}" aria-label="点赞">
          <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M12 21s-7.4-4.6-9.5-9.1C.9 8.4 2.7 5 6.1 5c2 0 3.4 1.1 4.2 2.3l1.7 2.5 1.7-2.5C14.5 6.1 15.9 5 17.9 5c3.4 0 5.2 3.4 3.6 6.9C19.4 16.4 12 21 12 21z"/></svg>
          <b class="dy-count dy-like-count">${fmtCount(item.like_count)}</b>
        </button>

        <button class="dy-rail-btn dy-act-comment" type="button" data-dy="comment" aria-label="查看评论">
          <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M21 11.5a8.4 8.4 0 0 1-8.5 8.5 9 9 0 0 1-3.2-.6L4 21l1.6-4.6A8.5 8.5 0 1 1 21 11.5z"/></svg>
          <b class="dy-count dy-comment-count">${fmtCount(item.comment_count)}</b>
        </button>

        <button class="dy-rail-btn dy-act-fav${item.favorited ? ' is-faved' : ''}" type="button" data-dy="favorite"
          data-faved="${Boolean(item.favorited)}" aria-label="收藏">
          <svg viewBox="0 0 24 24" aria-hidden="true"><path d="m12 3 2.7 5.6 6.1.9-4.4 4.3 1 6.1-5.4-2.9-5.4 2.9 1-6.1L3.2 9.5l6.1-.9z"/></svg>
          <b class="dy-count dy-fav-label">${item.favorited ? '已收藏' : '收藏'}</b>
        </button>

        <button class="dy-rail-btn dy-act-share" type="button" data-dy="share" aria-label="分享">
          <svg viewBox="0 0 24 24" aria-hidden="true"><path d="M4 12v7a1 1 0 0 0 1 1h14a1 1 0 0 0 1-1v-7"/><path d="M12 3v12"/><path d="m7 8 5-5 5 5"/></svg>
          <b class="dy-count">分享</b>
        </button>
      </div>

      <div class="dy-info">
        <a class="dy-author" href="#/profile/${Number(item.author_id)}">@${esc(item.author)}</a>
        <p class="dy-desc">${esc(desc)}</p>
        <div class="dy-tags">${tags}</div>
        <div class="dy-music">
          <span class="dy-music-disc" aria-hidden="true">
            <svg viewBox="0 0 24 24"><path d="M9 18V5l12-2v13"/><circle cx="6" cy="18" r="3"/><circle cx="18" cy="16" r="3"/></svg>
          </span>
          <span class="dy-music-text">原创音乐 · ${esc(item.author)}</span>
        </div>
      </div>
    </section>`;
  }

  function slides() {
    return S.feed ? $$('.dy-slide', S.feed) : [];
  }

  function bindSlides(fromIndex) {
    const all = slides();
    for (let i = Math.max(0, fromIndex); i < all.length; i += 1) {
      const slide = all[i];
      const video = $('.dy-video', slide);
      if (!video) continue;
      video.addEventListener('playing', () => slide.classList.add('is-playing'));
      video.addEventListener('loadeddata', () => {
        if (slide.classList.contains('is-active')) slide.classList.add('is-playing');
      });
      video.addEventListener('error', () => slide.classList.remove('is-playing'));
    }
  }

  function setActive(index, options = {}) {
    const all = slides();
    if (!all.length) return;
    const next = Math.max(0, Math.min(all.length - 1, index));
    if (S.active === next && !options.force) return;
    const prev = all[S.active];
    if (prev) {
      const prevVideo = $('.dy-video', prev);
      if (prevVideo) prevVideo.pause();
      prev.classList.remove('is-active', 'is-paused');
    }
    S.active = next;
    const slide = all[next];
    slide.classList.add('is-active');
    slide.classList.remove('is-paused');
    const video = $('.dy-video', slide);
    if (video) {
      if (!video.getAttribute('src')) video.src = video.dataset.src;
      video.muted = S.muted;
      const playing = video.play();
      if (playing && typeof playing.catch === 'function') playing.catch(() => {});
    }
    hydrateInteractionState(slide);
    if (next >= S.items.length - 2 && S.hasMore) loadFeed({ append: true });
  }

  /// 列表接口的 liked/favorited 可能来自共享缓存，不总是当前账号的准确状态；
  /// 激活某一屏时用详情接口校正一次（只发 1 个请求，失败保留列表值）。
  async function hydrateInteractionState(slide) {
    if (!token() || !slide) return;
    const index = Number(slide.dataset.index);
    const item = S.items[index];
    if (!item || item.__hydrating || item.__hydrated) return;
    item.__hydrating = true;
    try {
      const data = await api(`/api/videos/${Number(item.id)}`);
      if (!S.root || !S.items[index] || Number(S.items[index].id) !== Number(item.id)) return;
      const likeButton = $('.dy-act-like', slide);
      if (likeButton && !item.__likedTouched) {
        const liked = Boolean(data.liked);
        const count = Number(data.like_count) || 0;
        item.liked = liked;
        item.like_count = count;
        paintLike(likeButton, liked, count);
      }
      const favButton = $('.dy-act-fav', slide);
      if (favButton && !item.__favedTouched) {
        const faved = Boolean(data.favorited);
        item.favorited = faved;
        favButton.dataset.faved = String(faved);
        favButton.classList.toggle('is-faved', faved);
        const label = $('.dy-fav-label', favButton);
        if (label) label.textContent = faved ? '已收藏' : '收藏';
      }
      item.__hydrated = true;
    } catch (error) {
      /* 详情不可用时保留 feed 值，不打断浏览，下次激活再试 */
    } finally {
      item.__hydrating = false;
    }
  }

  function activeSlide() {
    return slides()[S.active] || null;
  }

  function go(delta) {
    if (!S.items.length) return;
    const base = S.active < 0 ? 0 : S.active;
    const target = Math.max(0, Math.min(S.items.length - 1, base + delta));
    if (target === S.active) return;
    setActive(target);
    if (S.feed) {
      S.feed.scrollTo({ top: target * S.feed.clientHeight, behavior: 'smooth' });
    }
  }

  function togglePlay(index) {
    const slide = slides()[index];
    if (!slide) return;
    const video = $('.dy-video', slide);
    if (!video) return;
    if (video.paused) {
      const playing = video.play();
      if (playing && typeof playing.catch === 'function') playing.catch(() => {});
      slide.classList.remove('is-paused');
    } else {
      video.pause();
      slide.classList.add('is-paused');
    }
  }

  function toggleMute() {
    S.muted = !S.muted;
    const button = S.root && $('#dyMute', S.root);
    if (button) {
      button.dataset.muted = String(S.muted);
      button.innerHTML = S.muted ? ICON_MUTE : ICON_SOUND;
      button.title = S.muted ? '开启声音' : '静音';
      button.setAttribute('aria-label', button.title);
    }
    $$('.dy-video', S.root).forEach((video) => { video.muted = S.muted; });
    if (!S.muted) {
      const video = activeSlide() && $('.dy-video', activeSlide());
      if (video) {
        const playing = video.play();
        if (playing && typeof playing.catch === 'function') playing.catch(() => {});
      }
    }
    toast(S.muted ? '已静音' : '已开启声音');
  }

  /* ---------------- 点赞 / 关注 / 收藏 / 分享 ---------------- */

  function popHeart(button) {
    if (!button) return;
    button.classList.remove('is-pop');
    // 强制重排，保证连续双击也能重新播放动画。
    void button.offsetWidth;
    button.classList.add('is-pop');
    window.setTimeout(() => button.classList.remove('is-pop'), 460);
  }

  function paintLike(button, liked, count) {
    if (!button) return;
    button.dataset.liked = String(Boolean(liked));
    button.dataset.raw = String(Math.max(0, Number(count) || 0));
    button.classList.toggle('is-liked', Boolean(liked));
    button.setAttribute('aria-pressed', String(Boolean(liked)));
    const counter = $('.dy-like-count', button);
    if (counter) counter.textContent = fmtCount(count);
    const slide = button.closest('.dy-slide');
    const item = slide ? S.items[Number(slide.dataset.index)] : null;
    if (item) {
      item.liked = Boolean(liked);
      item.like_count = Math.max(0, Number(count) || 0);
    }
  }

  async function setLike(slide, wantLiked) {
    const button = slide && $('.dy-act-like', slide);
    if (!button) return;
    const current = button.dataset.liked === 'true';
    if (current === wantLiked) {
      if (wantLiked) popHeart(button);
      return;
    }
    if (!token()) {
      toast('请先登录后再点赞');
      return;
    }
    const item = S.items[Number(slide.dataset.index)];
    if (item) item.__likedTouched = true;
    const before = Number(button.dataset.raw || 0);
    const next = Math.max(0, before + (wantLiked ? 1 : -1));
    paintLike(button, wantLiked, next);
    button.disabled = true;
    try {
      const id = Number(slide.dataset.videoId);
      const data = await api(`/api/videos/${id}/like`, { method: wantLiked ? 'POST' : 'DELETE' });
      const serverCount = data && typeof data.like_count === 'number' ? data.like_count : next;
      paintLike(button, wantLiked, serverCount);
      toast(wantLiked ? '点赞成功' : '已取消点赞');
    } catch (error) {
      paintLike(button, current, before);
      toast((wantLiked ? '点赞失败：' : '取消点赞失败：') + error.message);
    } finally {
      button.disabled = false;
    }
  }

  function burstHeart(slide, clientX, clientY) {
    if (!slide) return;
    const rect = slide.getBoundingClientRect();
    const heart = document.createElement('div');
    heart.className = 'dy-burst';
    heart.textContent = '♥';
    heart.setAttribute('aria-hidden', 'true');
    heart.style.left = `${Math.max(24, Math.min(rect.width - 24, clientX - rect.left))}px`;
    heart.style.top = `${Math.max(24, Math.min(rect.height - 24, clientY - rect.top))}px`;
    slide.appendChild(heart);
    window.setTimeout(() => heart.remove(), 780);
  }

  function doubleLike(slide, clientX, clientY) {
    if (!slide) return;
    burstHeart(slide, clientX, clientY);
    const button = $('.dy-act-like', slide);
    popHeart(button);
    // 抖音的双击只会点赞，不会取消；已经点过赞时只补一个红心动画。
    if (!button || button.dataset.liked === 'true') return;
    setLike(slide, true);
  }

  async function toggleFollow(slide) {
    if (!token()) { toast('请先登录后再关注'); return; }
    const button = slide && $('.dy-follow-plus', slide);
    const item = slide ? S.items[Number(slide.dataset.index)] : null;
    if (!button || !item) return;
    const me = await ensureMe();
    if (!me) { toast('登录状态已失效，请重新登录'); return; }
    if (Number(item.author_id) === Number(me)) return;
    const following = button.dataset.following === 'true';
    button.disabled = true;
    try {
      await api(`/api/users/${me}/follow?followee_id=${Number(item.author_id)}`, {
        method: following ? 'DELETE' : 'POST',
      });
      const now = !following;
      button.dataset.following = String(now);
      button.classList.toggle('is-following', now);
      button.textContent = now ? '✓' : '＋';
      item.author_following = now;
      toast(now ? '关注成功' : '已取消关注');
    } catch (error) {
      toast('关注失败：' + error.message);
    } finally {
      button.disabled = false;
    }
  }

  async function toggleFavorite(slide) {
    if (!token()) { toast('请先登录后再收藏'); return; }
    const button = slide && $('.dy-act-fav', slide);
    const item = slide ? S.items[Number(slide.dataset.index)] : null;
    if (!button || !item) return;
    const was = button.dataset.faved === 'true';
    item.__favedTouched = true;
    button.disabled = true;
    try {
      await api(`/api/videos/${Number(item.id)}/favorite`, { method: was ? 'DELETE' : 'POST' });
      const now = !was;
      button.dataset.faved = String(now);
      button.classList.toggle('is-faved', now);
      const label = $('.dy-fav-label', button);
      if (label) label.textContent = now ? '已收藏' : '收藏';
      item.favorited = now;
      toast(now ? '收藏成功' : '已取消收藏');
    } catch (error) {
      toast('收藏失败：' + error.message);
    } finally {
      button.disabled = false;
    }
  }

  function shareVideo(slide) {
    const id = slide ? slide.dataset.videoId : '';
    if (!id) return;
    const url = `${location.origin}${location.pathname}#/video/${id}`;
    const done = () => toast('链接已复制，去分享给朋友吧');
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(url).then(done).catch(() => fallbackCopy(url, done));
    } else {
      fallbackCopy(url, done);
    }
  }

  function fallbackCopy(text, done) {
    const area = document.createElement('textarea');
    area.value = text;
    area.style.cssText = 'position:fixed;left:-9999px;top:0;opacity:0';
    document.body.appendChild(area);
    area.select();
    try { document.execCommand('copy'); } catch (error) { /* 忽略 */ }
    area.remove();
    done();
  }

  /* ---------------- 评论抽屉 ---------------- */

  function openComments(index) {
    const item = S.items[index];
    if (!item || !S.drawer) return;
    S.drawerIndex = index;
    S.drawer.classList.add('is-open');
    S.drawer.setAttribute('aria-hidden', 'false');
    if (S.mask) S.mask.hidden = false;
    if (S.drawerTitle) S.drawerTitle.textContent = `共 ${fmtCount(item.comment_count)} 条评论`;
    if (S.commentList) S.commentList.innerHTML = '<div class="dy-comment-empty">加载评论…</div>';
    const wheel = S.feed;
    if (wheel) wheel.style.overflowY = 'hidden';
    loadComments(item);
  }

  async function loadComments(item) {
    try {
      const data = await api(`/api/videos/${Number(item.id)}/comments?limit=50`);
      if (!S.root || S.drawerIndex < 0) return;
      S.comments = data.items || [];
      renderComments();
    } catch (error) {
      if (!S.commentList) return;
      S.commentList.innerHTML = `<div class="dy-comment-empty">评论加载失败<br>${esc(error.message)}</div>`;
    }
  }

  function renderComments() {
    if (!S.commentList) return;
    if (!S.comments.length) {
      S.commentList.innerHTML = '<div class="dy-comment-empty">还没有评论<br>来抢首评吧</div>';
      return;
    }
    S.commentList.innerHTML = S.comments.map((comment) => {
      const name = comment.user || `用户${comment.user_id || ''}`;
      const initial = esc(Array.from(String(name || '?'))[0] || '?');
      const reply = comment.parent_user
        ? `<span class="dy-comment-reply"> · 回复 @${esc(comment.parent_user)}</span>` : '';
      return `<div class="dy-comment">
        <span class="dy-comment-avatar">${initial}</span>
        <div class="dy-comment-main">
          <div class="dy-comment-user">${esc(name)}${reply}</div>
          <div class="dy-comment-text">${esc(comment.content)}</div>
          <div class="dy-comment-time">${esc(timeAgo(comment.created_at))}</div>
        </div>
      </div>`;
    }).join('');
    S.commentList.scrollTop = 0;
  }

  function closeComments() {
    if (!S.drawer || !S.drawer.classList.contains('is-open')) return;
    S.drawer.classList.remove('is-open');
    S.drawer.setAttribute('aria-hidden', 'true');
    if (S.mask) S.mask.hidden = true;
    S.drawerIndex = -1;
    const input = S.root && $('#dyCommentInput', S.root);
    if (input) input.blur();
    if (S.feed) S.feed.style.overflowY = 'scroll';
  }

  async function submitComment(form) {
    const input = S.root && $('#dyCommentInput', S.root);
    const send = S.root && $('#dyCommentSend', S.root);
    if (!input) return;
    const content = input.value.trim();
    if (!content) { toast('评论不能为空'); input.focus(); return; }
    const item = S.items[S.drawerIndex];
    if (!item) return;
    if (!token()) { toast('请先登录后再评论'); return; }
    if (send) { send.disabled = true; send.textContent = '发送中…'; }
    try {
      const data = await api(`/api/videos/${Number(item.id)}/comments`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ content }),
      });
      const comment = data && data.comment
        ? data.comment
        : { user: '我', content, created_at: Math.floor(Date.now() / 1000) };
      S.comments.unshift(comment);
      const count = data && typeof data.comment_count === 'number'
        ? data.comment_count
        : (Number(item.comment_count) || 0) + 1;
      item.comment_count = count;
      const slide = slides()[S.drawerIndex];
      const counter = slide && $('.dy-comment-count', slide);
      if (counter) counter.textContent = fmtCount(count);
      if (S.drawerTitle) S.drawerTitle.textContent = `共 ${fmtCount(count)} 条评论`;
      renderComments();
      input.value = '';
      if (form) form.reset();
      toast(data && data.deduplicated ? '60 秒内重复评论，已去重' : '评论成功');
    } catch (error) {
      toast('评论失败：' + error.message);
    } finally {
      if (send) { send.disabled = false; send.textContent = '发送'; }
    }
  }

  /* ---------------- Tab ---------------- */

  function paintTabs() {
    if (!S.root) return;
    $$('.dy-tab', S.root).forEach((tab) => {
      const active = tab.dataset.tab === S.tab;
      tab.classList.toggle('active', active);
      tab.setAttribute('aria-selected', String(active));
    });
  }

  function switchTab(tab) {
    const next = tab === TAB_FOLLOWING ? TAB_FOLLOWING : TAB_RECOMMEND;
    if (next === S.tab) return;
    if (next === TAB_FOLLOWING && !token()) {
      toast('登录后查看关注内容');
      return;
    }
    S.tab = next;
    paintTabs();
    loadFeed({ tab: next });
  }

  /* ---------------- 事件绑定 ---------------- */

  function bindEvents() {
    const root = S.root;
    const feed = S.feed;

    root.addEventListener('click', (event) => {
      const control = event.target.closest('[data-dy]');
      if (!control) {
        if (event.target.closest('#dyMask')) closeComments();
        return;
      }
      const action = control.dataset.dy;
      const slide = control.closest('.dy-slide');
      if (action === 'like' && slide) {
        event.preventDefault();
        setLike(slide, control.dataset.liked !== 'true');
      } else if (action === 'comment' && slide) {
        event.preventDefault();
        openComments(Number(slide.dataset.index));
      } else if (action === 'favorite' && slide) {
        event.preventDefault();
        toggleFavorite(slide);
      } else if (action === 'share' && slide) {
        event.preventDefault();
        shareVideo(slide);
      } else if (action === 'follow' && slide) {
        event.preventDefault();
        toggleFollow(slide);
      } else if (action === 'tab') {
        event.preventDefault();
        switchTab(control.dataset.tab);
      } else if (action === 'mute') {
        event.preventDefault();
        toggleMute();
      } else if (action === 'drawer-close') {
        event.preventDefault();
        closeComments();
      } else if (action === 'retry') {
        event.preventDefault();
        loadFeed({ tab: S.tab });
      }
    });

    // 单击暂停 / 双击点赞：单击延迟 230ms，双击时取消单击定时器。
    feed.addEventListener('click', (event) => {
      if (Date.now() < S.suppressClickUntil) return;
      if (event.target.closest('[data-dy], a, .dy-drawer, .dy-mask')) return;
      const slide = event.target.closest('.dy-slide');
      if (!slide) return;
      clearTimeout(S.tapTimer);
      const index = Number(slide.dataset.index);
      S.tapTimer = window.setTimeout(() => {
        S.tapTimer = 0;
        togglePlay(index);
      }, 230);
    });

    feed.addEventListener('dblclick', (event) => {
      if (event.target.closest('[data-dy], a, .dy-drawer, .dy-mask')) return;
      const slide = event.target.closest('.dy-slide');
      if (!slide) return;
      clearTimeout(S.tapTimer);
      S.tapTimer = 0;
      doubleLike(slide, event.clientX, event.clientY);
    });

    // 触摸双击点赞：移动端不一定派发 dblclick，用手势自行判断（抖音标志性交互）。
    let touchStart = null;
    feed.addEventListener('touchstart', (event) => {
      const touch = event.changedTouches && event.changedTouches[0];
      const slide = event.target.closest('.dy-slide');
      touchStart = touch && slide
        ? { x: touch.clientX, y: touch.clientY, at: Date.now(), slide }
        : null;
    }, { passive: true });

    feed.addEventListener('touchend', (event) => {
      if (!touchStart) return;
      const touch = event.changedTouches && event.changedTouches[0];
      const start = touchStart;
      touchStart = null;
      if (!touch || event.target.closest('[data-dy], a, .dy-drawer, .dy-mask')) return;
      if (Date.now() - start.at > 400) return;
      if (Math.hypot(touch.clientX - start.x, touch.clientY - start.y) > 14) return;
      const now = Date.now();
      if (S.lastTapAt && now - S.lastTapAt < 320 && S.lastTapSlide === start.slide
          && Math.hypot(touch.clientX - S.lastTapX, touch.clientY - S.lastTapY) < 44) {
        S.lastTapAt = 0;
        S.lastTapSlide = null;
        clearTimeout(S.tapTimer);
        S.tapTimer = 0;
        S.suppressClickUntil = now + 450;
        doubleLike(start.slide, touch.clientX, touch.clientY);
      } else {
        S.lastTapAt = now;
        S.lastTapX = touch.clientX;
        S.lastTapY = touch.clientY;
        S.lastTapSlide = start.slide;
      }
    }, { passive: true });

    // 鼠标滚轮：一滚一屏（scroll-snap + 自定义阈值，触控板惯性不连续跳屏）。
    feed.addEventListener('wheel', (event) => {
      if (S.drawer && S.drawer.classList.contains('is-open')) return;
      if (Math.abs(event.deltaY) < 6) return;
      event.preventDefault();
      const now = performance.now();
      if (now < S.wheelLock) return;
      S.wheelLock = now + 420;
      go(event.deltaY > 0 ? 1 : -1);
    }, { passive: false });

    feed.addEventListener('scroll', () => {
      if (S.scrollRaf) return;
      S.scrollRaf = requestAnimationFrame(() => {
        S.scrollRaf = 0;
        if (!S.feed || !S.items.length) return;
        const height = Math.max(1, S.feed.clientHeight);
        const index = Math.round(S.feed.scrollTop / height);
        if (index >= 0 && index < S.items.length && index !== S.active) setActive(index);
      });
    }, { passive: true });

    const form = $('#dyCommentForm', root);
    if (form) {
      form.addEventListener('submit', (event) => {
        event.preventDefault();
        submitComment(form);
      });
    }

  }

  function onKeydown(event) {
    if (!S.root) return;
    if (event.defaultPrevented) return;
    const tag = String((event.target && event.target.tagName) || '').toLowerCase();
    const editing = tag === 'input' || tag === 'textarea' || (event.target && event.target.isContentEditable);
    if (editing) {
      if (event.key === 'Escape') closeComments();
      return;
    }
    if (event.key === 'Escape') { closeComments(); return; }
    // 评论抽屉打开时把方向键留给评论列表滚动，不切视频。
    if (S.drawer && S.drawer.classList.contains('is-open')) return;
    const interactive = Boolean(event.target && event.target.closest
      && event.target.closest('button, a, input, textarea, [contenteditable]'));
    if (interactive && event.key === ' ') return;
    if (event.key === 'ArrowDown' || event.key === 'PageDown') {
      event.preventDefault();
      go(1);
    } else if (event.key === 'ArrowUp' || event.key === 'PageUp') {
      event.preventDefault();
      go(-1);
    } else if (event.key === ' ') {
      event.preventDefault();
      togglePlay(S.active);
    }
  }

  function onResize() {
    clearTimeout(S.resizeTimer);
    S.resizeTimer = window.setTimeout(() => {
      if (!S.root || !S.feed || S.active < 0) return;
      S.feed.scrollTop = S.active * S.feed.clientHeight;
    }, 120);
  }

  /* ---------------- 启动 ---------------- */

  // 部分路由跳转用 history.replaceState（不触发 hashchange），
  // 用低频巡检兜底，保证「模式持久化 + 切路由后自动开/关」始终一致。
  function startModeWatcher() {
    if (S.pollTimer) return;
    S.pollTimer = window.setInterval(() => {
      if (readMode() !== 'portrait') {
        if (S.root) close();
        return;
      }
      const shouldOpen = currentRoute() === 'feed';
      if (shouldOpen && !S.root) open();
      else if (!shouldOpen && S.root) close();
    }, 800);
  }

  function boot() {
    document.addEventListener('keydown', onKeydown);
    window.addEventListener('resize', onResize);
    window.addEventListener('hashchange', syncVisibility);
    startModeWatcher();
    syncVisibility();
  }

  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', boot);
  } else {
    boot();
  }

  window.DouyinPortrait = {
    mode: readMode,
    setMode,
    open,
    close,
    isOpen,
    refresh: () => (S.root ? loadFeed({ tab: S.tab }) : undefined),
  };
})();
