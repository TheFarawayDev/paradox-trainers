/* Paradox website: the live parts (latest release, game catalog, cover art). Release data comes
   from the GitHub releases API; the page shows only the files themselves, not the repository.
   Cover art comes from Steam's public image server and is never copied into this site.
   It also runs the fades: blocks below the fold fade in as they scroll into view, and the header
   turns solid once the page has scrolled.
   Every page works without this script; it only fills in data and adds motion. Nothing is hidden
   unless this script is running and can show it again. No dependencies, no tracking. */
(function () {
  'use strict';

  var REPO = 'TheFarawayDev/paradox-trainers';
  var RELEASES_API = 'https://api.github.com/repos/' + REPO + '/releases?per_page=10';
  var CACHE_KEY = 'paradox.releases.v1';
  var CACHE_TTL = 10 * 60 * 1000;

  /* ---------- small DOM helpers (text only, never innerHTML with data) ---------- */
  function h(tag, attrs) {
    var el = document.createElement(tag);
    if (attrs) {
      Object.keys(attrs).forEach(function (k) {
        var v = attrs[k];
        if (v === null || v === undefined || v === false) return;
        if (k === 'class') el.className = v;
        else if (k === 'style') el.style.cssText = v;
        else if (k === 'text') el.textContent = v;
        else el.setAttribute(k, v === true ? '' : String(v));
      });
    }
    for (var i = 2; i < arguments.length; i++) append(el, arguments[i]);
    return el;
  }
  function append(el, child) {
    if (child === null || child === undefined || child === false) return;
    if (Array.isArray(child)) { child.forEach(function (c) { append(el, c); }); return; }
    el.appendChild(typeof child === 'string' ? document.createTextNode(child) : child);
  }
  function clear(el) { while (el.firstChild) el.removeChild(el.firstChild); }
  var SVGNS = 'http://www.w3.org/2000/svg';
  var ICONS = {
    clock: ['M8 4.5V8l2.5 1.5', 'C8 8 6.5'],
    alert: ['M8 2.5 14 13H2Z', 'M8 6.5v3', 'M8 11.3v.2'],
    download: ['M8 2.5v8', 'M4.5 7 8 10.5 11.5 7', 'M3 13.5h10'],
    code: ['M5.5 4.5 2 8l3.5 3.5', 'M10.5 4.5 14 8l-3.5 3.5'],
    info: ['M8 7.5v4', 'M8 5v.2', 'C8 8 6.5']
  };
  function icon(name) {
    var svg = document.createElementNS(SVGNS, 'svg');
    svg.setAttribute('class', 'ico');
    svg.setAttribute('viewBox', '0 0 16 16');
    svg.setAttribute('aria-hidden', 'true');
    (ICONS[name] || []).forEach(function (d) {
      var node;
      if (d.charAt(0) === 'C') {
        var p = d.slice(1).split(' ');
        node = document.createElementNS(SVGNS, 'circle');
        node.setAttribute('cx', p[0]); node.setAttribute('cy', p[1]); node.setAttribute('r', p[2]);
      } else {
        node = document.createElementNS(SVGNS, 'path');
        node.setAttribute('d', d);
      }
      svg.appendChild(node);
    });
    return svg;
  }

  /* ---------- formatting ---------- */
  /* ---------- motion ----------
     Scroll reveal: a block that is below the fold when reveal() runs is hidden (class rv), then
     fades in and rises once when it scrolls into view, 60ms after its neighbour. A block that is
     already on screen is never hidden. With reduced motion, or without IntersectionObserver,
     reveal() does nothing at all, so every block stays visible. */
  var REDUCED = !!(window.matchMedia && window.matchMedia('(prefers-reduced-motion: reduce)').matches);
  /* A browser that is driven by a tool or runs headless (a screenshot, a test) gets the finished
     page at once, with no entrance and nothing hidden, so a capture never lands in the middle of
     a fade. Such a browser reports navigator.webdriver or names itself Headless. */
  if (navigator.webdriver || /Headless/.test(navigator.userAgent || '')) {
    REDUCED = true;
    document.documentElement.classList.add('still');
  }
  var REVEAL = ['.readout-rule', '.section-head', '.posters > .shot', '.gallery > .shot', '.pipeline > li', '.steps > li', '.note',
    '.mp-copy', '.mp-art', '.cards.three', '.games-mini > li', '.faq > details', '.featured', '.toolbar', '.game-list > li',
    '.detail-head', '.detail-cheats', '.detail-side > *', '.timeline > .entry', '.split > .panel', '.side-stack > .panel',
    '.section > .wrap > .panel', '.credits > .panel'].join(', ');
  var REVEAL_MS = 450, STAGGER_MS = 60, STAGGER_MAX = 4;
  var revealIO = null, revealPending = [];

  /* Delay for the next block of a group: 0, 60, 120ms and so on, the same from the fifth on. */
  function staggerer() {
    var parents = [], counts = [];
    return function (el) {
      var i = parents.indexOf(el.parentNode);
      if (i === -1) { i = parents.push(el.parentNode) - 1; counts[i] = 0; }
      return Math.min(counts[i]++, STAGGER_MAX) * STAGGER_MS;
    };
  }
  function unstyle(el, prop) {
    el.style[prop] = '';
    if (!el.getAttribute('style')) el.removeAttribute('style');
  }
  function revealDone(el) {
    el.classList.remove('rv'); el.classList.remove('rv-in');
    unstyle(el, 'transitionDelay');
  }
  /* delay < 0 shows the block at once, with no fade */
  function revealNow(el, delay) {
    var i = revealPending.indexOf(el);
    if (i === -1) return;
    revealPending.splice(i, 1);
    revealIO.unobserve(el);
    if (delay < 0) { revealDone(el); return; }
    el.style.transitionDelay = delay + 'ms';
    el.classList.add('rv-in');
    window.setTimeout(function () { revealDone(el); }, delay + REVEAL_MS + 100);
  }
  function onReveal(entries) {
    var delay = staggerer(), any = false;
    entries.forEach(function (e) {
      if (!e.isIntersecting) return;
      any = true;
      revealNow(e.target, delay(e.target));
    });
    /* after a jump (an anchor link, the End key) the blocks that were skipped are shown at once */
    if (any) revealPending.slice().forEach(function (el) { if (el.getBoundingClientRect().bottom < 0) revealNow(el, -1); });
  }
  /* A block that site.js adds to a part of the page that is on screen: a CSS animation that ends
     on the block's normal style. */
  function enter(el, delay) {
    if (REDUCED) return;
    el.style.animationDelay = delay + 'ms';
    el.classList.add('enter');
    window.setTimeout(function () { el.classList.remove('enter'); unstyle(el, 'animationDelay'); }, delay + REVEAL_MS + 100);
  }
  function enterChildren(box) {
    var delay = staggerer();
    Array.prototype.forEach.call(box.children, function (c) { enter(c, delay(c)); });
  }
  /* added: the blocks were just written by this script, so the ones on screen fade in too */
  function reveal(root, added) {
    if (REDUCED || !('IntersectionObserver' in window)) return;
    if (!revealIO) revealIO = new IntersectionObserver(onReveal, { rootMargin: '0px 0px -32px 0px' });
    /* forget blocks that have been replaced since */
    revealPending = revealPending.filter(function (el) {
      if (document.documentElement.contains(el)) return true;
      revealIO.unobserve(el); return false;
    });
    var vh = window.innerHeight || document.documentElement.clientHeight;
    var delay = staggerer();
    Array.prototype.forEach.call(root.querySelectorAll(REVEAL), function (el) {
      if (el.classList.contains('rv') || (el.parentElement && el.parentElement.closest(REVEAL))) return;
      var r = el.getBoundingClientRect();
      if (r.top >= vh) { el.classList.add('rv'); revealPending.push(el); revealIO.observe(el); }
      else if (added && r.width && r.bottom > 0) enter(el, delay(el));
    });
  }
  /* The header is clear at the very top of the page and solid after a few pixels of scrolling. */
  function initHeader() {
    var header = document.querySelector('.site-header');
    if (!header) return;
    var atTop = null;
    function update() {
      var t = (window.pageYOffset || document.documentElement.scrollTop || 0) < 8;
      if (t !== atTop) { atTop = t; header.classList.toggle('at-top', t); }
    }
    header.style.transition = 'none'; /* no fade for the first state */
    update();
    void header.offsetWidth;
    unstyle(header, 'transition');
    window.addEventListener('scroll', update, { passive: true });
  }

  function fmtDate(iso) {
    if (!iso) return '';
    var m = /^(\d{4}-\d{2}-\d{2})/.exec(String(iso));
    return m ? m[1] : String(iso);
  }
  function fmtSize(bytes) {
    if (typeof bytes !== 'number' || !isFinite(bytes)) return '';
    if (bytes < 1024) return bytes + ' B';
    var units = ['KB', 'MB', 'GB'], v = bytes, i = -1;
    do { v /= 1024; i++; } while (v >= 1024 && i < units.length - 1);
    return (v >= 100 ? v.toFixed(0) : v.toFixed(1)) + ' ' + units[i];
  }
  function fmtTime(date) {
    var hh = String(date.getHours()).padStart(2, '0');
    var mm = String(date.getMinutes()).padStart(2, '0');
    return hh + ':' + mm;
  }

  /* ---------- releases: fetch, cache, parse ---------- */
  function readCache() {
    try {
      var raw = window.sessionStorage.getItem(CACHE_KEY);
      if (!raw) return null;
      var c = JSON.parse(raw);
      return c && Array.isArray(c.data) && typeof c.at === 'number' ? c : null;
    } catch (e) { return null; }
  }
  function writeCache(data) {
    try { window.sessionStorage.setItem(CACHE_KEY, JSON.stringify({ at: Date.now(), data: data })); } catch (e) { /* storage full or blocked */ }
  }
  function slimRelease(r) {
    return {
      tag: String(r.tag_name || ''),
      name: String(r.name || r.tag_name || ''),
      pre: !!r.prerelease,
      date: r.published_at || r.created_at || '',
      body: String(r.body || '').slice(0, 20000),
      assets: (Array.isArray(r.assets) ? r.assets : []).map(function (a) {
        return {
          name: String(a.name || ''),
          size: typeof a.size === 'number' ? a.size : null,
          date: a.updated_at || a.created_at || '',
          url: String(a.browser_download_url || ''),
          digest: typeof a.digest === 'string' ? a.digest : null
        };
      })
    };
  }
  function getReleases() {
    var cached = readCache();
    if (cached && Date.now() - cached.at < CACHE_TTL) return Promise.resolve({ data: cached.data, from: 'cache' });
    if (!window.fetch) return Promise.reject({ kind: 'network' });
    return fetch(RELEASES_API, { headers: { Accept: 'application/vnd.github+json' } }).then(function (res) {
      if (res.status === 403 || res.status === 429) {
        var remaining = res.headers.get('x-ratelimit-remaining');
        var reset = parseInt(res.headers.get('x-ratelimit-reset') || '', 10);
        var retry = parseInt(res.headers.get('retry-after') || '', 10);
        var err = { kind: remaining === '0' || res.status === 429 || retry ? 'ratelimit' : 'http', status: res.status };
        if (reset) err.reset = new Date(reset * 1000);
        else if (retry) err.reset = new Date(Date.now() + retry * 1000);
        throw err;
      }
      if (!res.ok) throw { kind: 'http', status: res.status };
      return res.json();
    }, function () {
      throw { kind: 'network' };
    }).then(function (json) {
      if (!Array.isArray(json)) throw { kind: 'format' };
      var data = json.filter(function (r) { return r && !r.draft; }).map(slimRelease);
      writeCache(data);
      return { data: data, from: 'network' };
    }).catch(function (err) {
      if (err instanceof Error) err = { kind: 'format' };
      if (cached) return { data: cached.data, from: 'stale', error: err };
      throw err;
    });
  }
  function pickLatest(releases) {
    for (var i = 0; i < releases.length; i++) if (!releases[i].pre) return releases[i];
    return releases[0] || null;
  }
  var SKIP_ASSET = /\.(sha256|sha256sum|sig|minisig|asc|txt)$|^(manifest|catalog)\.json$|checksums?/i;
  function mainAsset(release) {
    var list = release.assets.filter(function (a) { return a.url && !SKIP_ASSET.test(a.name); });
    var tests = [/setup.*\.exe$/i, /paradox.*\.zip$/i, /\.zip$/i, /\.exe$/i, /\.msi$/i];
    for (var t = 0; t < tests.length; t++) {
      for (var i = 0; i < list.length; i++) if (tests[t].test(list[i].name)) return list[i];
    }
    return list[0] || null;
  }
  function errorText(err) {
    if (err && err.kind === 'ratelimit') {
      return 'The download server limits how often a browser can ask for the release list, and that limit is used up for now' +
        (err.reset ? ' (it resets at ' + fmtTime(err.reset) + ' local time).' : '.');
    }
    if (err && err.kind === 'network') return 'The download server could not be reached. Check your connection; a browser extension may also be blocking it.';
    if (err && err.status) return 'The download server answered with an error (HTTP ' + err.status + ').';
    return 'The download server sent an answer this page could not read.';
  }

  /* ---------- home page: one line under the download button ---------- */
  function initReleaseLine(el) {
    getReleases().then(function (res) {
      var latest = pickLatest(res.data);
      clear(el);
      if (!latest) {
        append(el, [h('span', { class: 'dot warn', 'aria-hidden': 'true' }), h('span', null, 'First release coming soon, for Windows 10 and 11')]);
        return;
      }
      append(el, [h('span', { class: 'dot good', 'aria-hidden': 'true' }),
        h('span', null, (latest.name || latest.tag) + (latest.pre ? ' (pre-release)' : '') + ', released ' + fmtDate(latest.date) + ', for Windows 10 and 11')]);
    }).catch(function () { /* keep the static text */ });
  }

  /* ---------- download page ---------- */
  function stateBlock(iconName, title, paragraphs, buttons) {
    return h('div', { class: 'state' },
      h('div', { class: 'state-icon' }, icon(iconName)),
      h('div', { class: 'state-body' },
        h('h2', { text: title }),
        paragraphs.map(function (p) { return h('p', null, p); }),
        buttons && buttons.length ? h('div', { class: 'btn-row' }, buttons) : null));
  }
  function renderNoRelease(panel) {
    clear(panel);
    append(panel, stateBlock('clock', 'First release coming soon', [
      'Paradox has no published release yet. The first one will appear here as soon as it is out.'
    ], [
      h('a', { class: 'btn', href: 'index.html#games' }, 'See supported games')
    ]));
  }
  function renderError(panel, err) {
    clear(panel);
    append(panel, stateBlock('alert', 'Could not load the release list', [
      errorText(err),
      'Wait a moment and try again.'
    ], [
      (function () {
        var b = h('button', { class: 'btn primary', type: 'button' }, 'Try again');
        b.addEventListener('click', function () {
          try { window.sessionStorage.removeItem(CACHE_KEY); } catch (e) { /* ignore */ }
          loadDownloads(panel);
        });
        return b;
      })()
    ]));
  }
  function renderRelease(panel, releases, latest, res) {
    clear(panel);
    var main = mainAsset(latest);
    var head = h('div', { class: 'panel-head' },
      h('h2', { text: latest.name || latest.tag }),
      latest.pre ? h('span', { class: 'badge warn' }, 'Pre-release') : h('span', { class: 'badge good' }, 'Latest'),
      latest.tag && latest.name !== latest.tag ? h('span', { class: 'badge' }, latest.tag) : null);
    append(panel, head);
    append(panel, h('p', { class: 'panel-sub' }, 'Released ' + fmtDate(latest.date) + '. For Windows 10 and 11' + (main && main.size ? ', ' + fmtSize(main.size) : '') + '.'));
    var buttons = [];
    if (main) buttons.push(h('a', { class: 'btn primary lg', href: main.url }, icon('download'), 'Download Paradox'));
    append(panel, h('div', { class: 'btn-row' }, buttons));
    if (main) append(panel, h('p', { class: 'panel-sub' }, 'This is the installer. Run it and choose Install.'));

    if (!main) append(panel, h('p', { class: 'panel-sub' }, 'This release has no download attached yet.'));

    var older = releases.filter(function (r) { return r !== latest; }).slice(0, 5);
    if (older.length) {
      append(panel, h('div', { class: 'release-notes' },
        h('h3', { text: 'Earlier releases' }),
        h('ul', { class: 'older' }, older.map(function (r) {
          var file = mainAsset(r);
          return h('li', null, file ? h('a', { href: file.url, text: r.name || r.tag }) : h('span', { text: r.name || r.tag }),
            h('span', { class: 'muted small', text: fmtDate(r.date) + (r.pre ? ', pre-release' : '') }));
        }))));
    }
    if (res.from === 'stale') {
      append(panel, h('p', { class: 'panel-sub small' }, 'Showing the list loaded earlier in this tab. ' + errorText(res.error)));
    }
  }
  function loadDownloads(panel) {
    clear(panel);
    append(panel, h('div', { class: 'loading', role: 'status' }, h('span', { class: 'spinner', 'aria-hidden': 'true' }), 'Checking for the latest release...'));
    getReleases().then(function (res) {
      var latest = pickLatest(res.data);
      if (!latest) renderNoRelease(panel);
      else renderRelease(panel, res.data, latest, res);
      enterChildren(panel);
    }).catch(function (err) { renderError(panel, err); enterChildren(panel); });
  }

  /* ---------- games: catalog ---------- */
  var STATUS = {
    ready: { label: 'Ready', cls: 'good', order: 0 },
    beta: { label: 'Beta', cls: 'info', order: 1 },
    legacy: { label: 'Standalone launcher', cls: 'warn', order: 2 },
    planned: { label: 'Planned', cls: '', order: 3 }
  };
  var MULTI = {
    plugin: { answer: 'Yes, synced for everyone running Paradox', order: 0 },
    local: { answer: 'No, cheats stay on this PC', order: 1 },
    blocked: { answer: 'No, single player only', order: 2 }
  };
  function normalize(catalog) {
    var games = catalog && Array.isArray(catalog.games) ? catalog.games : [];
    return games.filter(function (g) { return g && typeof g === 'object' && g.name && !g.hidden; }).map(function (g) {
      var t = g.trainer && typeof g.trainer === 'object' ? g.trainer : {};
      return {
        id: String(g.id || g.name).toLowerCase().replace(/[^a-z0-9-]/g, '-'), name: String(g.name), summary: g.summary ? String(g.summary) : '',
        process: g.process ? String(g.process) : '',
        status: STATUS[g.status] ? g.status : 'planned', stores: g.stores || {}, path: g.path ? String(g.path) : '',
        version: t.version ? String(t.version) : '', updated: t.updated ? String(t.updated) : '',
        author: t.author ? String(t.author) : '',
        cheats: typeof t.cheats === 'number' ? t.cheats : (Array.isArray(g.cheat_names) ? g.cheat_names.length : null),
        categories: typeof t.categories === 'number' ? t.categories : null,
        multiplayer: MULTI[t.multiplayer] ? t.multiplayer : 'blocked',
        cheatNames: Array.isArray(g.cheat_names) ? g.cheat_names.map(String) : [],
        inGame: !!(g.plugin && typeof g.plugin === 'object'),
        menuKey: g.plugin && typeof g.plugin === 'object' && g.plugin.menu_key ? String(g.plugin.menu_key) : 'Insert',
        cheatGroups: g.cheat_groups && typeof g.cheat_groups === 'object' && !Array.isArray(g.cheat_groups) ? g.cheat_groups : null
      };
    }).sort(function (a, b) {
      return STATUS[a.status].order - STATUS[b.status].order || a.name.localeCompare(b.name);
    });
  }
  function getCatalog() {
    if (getCatalog.p) return getCatalog.p;
    if (!window.fetch) return Promise.reject({ kind: 'network' });
    function load(url) {
      return fetch(url, { cache: 'no-cache' }).then(function (res) {
        if (res.status === 404) return null;
        if (!res.ok) throw { kind: 'http', status: res.status };
        return res.json().catch(function () { throw { kind: 'format' }; });
      }, function () { throw { kind: 'network' }; });
    }
    getCatalog.p = load('catalog.json').then(function (data) {
      if (data) return { data: data, sample: false };
      return load('catalog.sample.json').then(function (sample) {
        if (!sample) throw { kind: 'missing' };
        return { data: sample, sample: true };
      });
    });
    return getCatalog.p;
  }
  /* The list on the home page: each game's name, whether its trainer is ready, and whether it
     works in multiplayer. No pictures. */
  function initGamesList(body) {
    getCatalog().then(function (res) {
      if (res.sample) return; /* keep the static list rather than show sample data */
      var games = normalize(res.data);
      if (!games.length) return;
      clear(body);
      games.forEach(function (g) {
        var st = STATUS[g.status];
        body.appendChild(h('tr', null,
          h('th', { scope: 'row', text: g.name }),
          h('td', null, h('span', { class: 'badge ' + st.cls }, st.label)),
          h('td', { text: MULTI[g.multiplayer].answer })));
      });
    }).catch(function () { /* keep the static list */ });
  }

  function initCreditsAuthors(el) {
    getCatalog().then(function (res) {
      if (res.sample) return; /* keep the static list rather than show sample data */
      var games = normalize(res.data).filter(function (g) { return g.author; });
      if (!games.length) return;
      clear(el);
      games.forEach(function (g) { el.appendChild(h('li', null, h('b', { text: g.name }), h('span', { text: 'Trainer by ' + g.author }))); });
    }).catch(function () { /* keep the static list */ });
  }

  /* ---------- screenshot viewer ----------
     A screenshot link opens the picture in a dialog over the page instead of leaving it. Without
     <dialog> (or with a modifier key held) the link works as a normal link to the file. */
  function initViewer(links) {
    if (typeof HTMLDialogElement === 'undefined') return;
    var img = h('img', { alt: '' });
    var caption = h('p', { class: 'viewer-caption' });
    var close = h('button', { class: 'btn sm', type: 'button', text: 'Close' });
    var dlg = h('dialog', { class: 'viewer', 'aria-label': 'Screenshot' },
      h('div', { class: 'viewer-bar' }, caption, close), h('div', { class: 'viewer-img' }, img));
    document.body.appendChild(dlg);
    close.addEventListener('click', function () { dlg.close(); });
    /* a click on the dim area around the picture closes it too */
    dlg.addEventListener('click', function (e) { if (e.target === dlg) dlg.close(); });
    Array.prototype.forEach.call(links, function (a) {
      a.addEventListener('click', function (e) {
        if (e.ctrlKey || e.metaKey || e.shiftKey || e.altKey || e.button !== 0) return;
        var small = a.querySelector('img');
        var cap = a.parentNode.querySelector('figcaption');
        e.preventDefault();
        img.src = a.getAttribute('href');
        img.alt = small ? small.alt : '';
        if (small && small.getAttribute('width')) {
          img.width = Number(small.getAttribute('width'));
          img.height = Number(small.getAttribute('height'));
        }
        dlg.classList.toggle('tall', img.height > img.width);
        caption.textContent = cap ? cap.textContent : '';
        dlg.showModal();
      });
    });
  }

  /* ---------- start ---------- */
  function start() {
    initHeader();
    var shots = document.querySelectorAll('.shot > a');
    if (shots.length) initViewer(shots);
    var line = document.querySelector('[data-release-line]');
    if (line) initReleaseLine(line);
    var panel = document.querySelector('[data-release-panel]');
    if (panel) loadDownloads(panel);
    var list = document.querySelector('[data-games-list]');
    if (list) initGamesList(list);
    var authors = document.querySelector('[data-credits-authors]');
    if (authors) initCreditsAuthors(authors);
    /* last, when the page has its final static layout */
    reveal(document, false);
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start);
  else start();
})();
