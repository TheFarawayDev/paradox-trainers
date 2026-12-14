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
  /* SHA-256 values: the asset's own digest from the API when GitHub provides it, otherwise a line
     in the release notes that holds the file name and a 64-digit hex value (sha256sum format,
     tables, or "name: hash"). A hash alone on the line after the name also counts. */
  function hashFor(release, asset) {
    if (asset.digest && /^sha256:[0-9a-f]{64}$/i.test(asset.digest)) return { value: asset.digest.slice(7).toLowerCase(), source: 'the release' };
    var lines = release.body.split(/\r?\n/);
    var re = /\b[0-9a-fA-F]{64}\b/;
    for (var i = 0; i < lines.length; i++) {
      var m = re.exec(lines[i]);
      if (!m) continue;
      if (lines[i].indexOf(asset.name) !== -1) return { value: m[0].toLowerCase(), source: 'release notes' };
      for (var j = i - 1; j >= 0 && j >= i - 2; j--) {
        if (!lines[j].trim()) continue;
        if (lines[j].indexOf(asset.name) !== -1 && !re.test(lines[j])) return { value: m[0].toLowerCase(), source: 'release notes' };
        break;
      }
    }
    return null;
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
        append(el, [h('span', { class: 'dot warn', 'aria-hidden': 'true' }), h('span', null, 'First release coming soon, for Windows 10 and 11, 64-bit')]);
        return;
      }
      append(el, [h('span', { class: 'dot good', 'aria-hidden': 'true' }),
        h('span', null, (latest.name || latest.tag) + (latest.pre ? ' (pre-release)' : '') + ', released ' + fmtDate(latest.date) + ', for Windows 10 and 11, 64-bit')]);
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
      'Paradox has no published release yet. The first build will appear here as soon as it is out, with its size, date and SHA-256 checksum.'
    ], [
      h('a', { class: 'btn', href: 'games.html' }, 'See supported games')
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
    append(panel, h('p', { class: 'panel-sub' }, 'Released ' + fmtDate(latest.date) + '. Windows 10 and 11, 64-bit.'));
    var buttons = [];
    if (main) buttons.push(h('a', { class: 'btn primary lg', href: main.url }, icon('download'), 'Download ' + main.name));
    append(panel, h('div', { class: 'btn-row' }, buttons));
    if (main && /setup.*\.exe$/i.test(main.name)) {
      append(panel, h('p', { class: 'panel-sub' }, 'This is the installer. Run it and choose Install; it needs no administrator rights.'));
    }

    if (latest.assets.length) {
      var rows = latest.assets.map(function (a) {
        var hash = hashFor(latest, a);
        return h('tr', null,
          h('td', null,
            h('div', { class: 'file', text: a.name }),
            hash ? h('code', { class: 'hash', title: 'SHA-256 from ' + hash.source }, hash.value)
                 : h('span', { class: 'hash none' }, 'No SHA-256 listed')),
          h('td', { class: 'num' }, h('span', { class: 'size-chip', text: fmtSize(a.size) })),
          h('td', { class: 'num', text: fmtDate(a.date) }),
          h('td', { class: 'act' }, h('a', { class: 'btn sm', href: a.url, 'aria-label': 'Download ' + a.name }, 'Download')));
      });
      append(panel, h('div', { class: 'table-wrap' },
        h('table', { class: 'assets' },
          h('caption', { class: 'visually-hidden', text: 'Files in ' + (latest.name || latest.tag) }),
          h('thead', null, h('tr', null,
            h('th', { scope: 'col', text: 'File and SHA-256' }),
            h('th', { scope: 'col', class: 'num', text: 'Size' }),
            h('th', { scope: 'col', class: 'num', text: 'Date' }),
            h('th', { scope: 'col', class: 'act' }, h('span', { class: 'visually-hidden', text: 'Download' })))),
          h('tbody', null, rows))));
    } else {
      append(panel, h('p', { class: 'panel-sub' }, 'This release has no files attached yet.'));
    }

    var older = releases.filter(function (r) { return r !== latest; }).slice(0, 5);
    if (older.length) {
      append(panel, h('div', { class: 'release-notes' },
        h('h3', { text: 'Earlier releases' }),
        h('ul', { class: 'older' }, older.map(function (r) {
          var file = mainAsset(r);
          return h('li', null, file ? h('a', { href: file.url, text: r.name || r.tag }) : h('span', { text: r.name || r.tag }),
            h('span', { class: 'muted small', text: fmtDate(r.date) + (r.pre ? ', pre-release' : '') + (file ? ', ' + file.name : '') }));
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
    plugin: { label: 'Synced, all players need Paradox', short: 'Synced multiplayer', order: 0,
      tip: 'Each edit is applied on every PC. Every player in the session runs Paradox with the same trainer version.' },
    local: { label: 'Single player / local only', short: 'Local only', order: 1,
      tip: 'Cheats change this PC only and are not synced to other players.' },
    blocked: { label: 'Single player only', short: 'Single player', order: 2,
      tip: 'Cheats turn off while the game is in an online session.' }
  };
  /* Hand-made cover art; every other game gets a cover drawn from its id. Both are the first
     picture and the fallback: a game with a Steam app id shows its real cover once that loads. */
  var COVERS = { supremeruler2030: 'assets/img/cover-supremeruler2030.svg' };

  /* ---------- real cover art from Steam ----------
     The portrait library cover (600 x 900) for a Steam app id. It is preloaded off screen and
     put on the page only after it has loaded, so a blocked or missing picture never shows as a
     broken image: the local drawing just stays. One request per app id per page. */
  var STEAM_COVER = 'https://cdn.cloudflare.steamstatic.com/steam/apps/{id}/library_600x900.jpg';
  var steamArt = {};
  function steamCover(appId, done) {
    var id = String(appId === null || appId === undefined ? '' : appId);
    if (!/^[1-9]\d{0,9}$/.test(id)) return;
    var entry = steamArt[id];
    if (!entry) {
      entry = steamArt[id] = { state: 'loading', url: STEAM_COVER.replace('{id}', id), waiting: [] };
      var probe = new Image();
      probe.referrerPolicy = 'no-referrer';
      probe.onload = function () {
        entry.state = probe.naturalWidth > 0 ? 'ok' : 'failed';
        var waiting = entry.waiting; entry.waiting = [];
        if (entry.state === 'ok') waiting.forEach(function (fn) { fn(entry.url); });
      };
      probe.onerror = function () { entry.state = 'failed'; entry.waiting = []; };
      probe.src = entry.url;
    }
    if (entry.state === 'ok') done(entry.url);
    else if (entry.state === 'loading') entry.waiting.push(done);
  }
  /* Swaps a cover picture (an <img>, or the wrapper around a drawn cover) for the real one. */
  function upgradeCover(el, appId) {
    steamCover(appId, function (url) {
      var img = el;
      if (el.tagName !== 'IMG') {
        img = el.querySelector('img');
        if (!img) { img = h('img', { class: 'cover-img', alt: '', decoding: 'async' }); clear(el); el.appendChild(img); }
      }
      img.referrerPolicy = 'no-referrer';
      img.removeAttribute('loading');
      img.width = 600; img.height = 900;
      img.src = url;
      img.classList.add('is-art');
      var box = img.parentNode;
      if (box && box.classList && box.classList.contains('game-cover')) box.classList.add('has-art');
    });
  }
  /* Cheat groups, taken from the pages of each trainer. A catalog entry can also carry its own
     "cheat_groups" ({ "Group": ["Cheat", ...] }); anything not in a group is listed under "Other". */
  var GROUPS = {
    supremeruler2030: [
      ['Countries', ['Edit treasury', 'Add money', 'Infinite money', 'Freeze approval', 'Edit stockpiles', 'Annex, liberate or puppet']],
      ['Government', ['Appoint leader and cabinet', 'Change government type', 'Hold elections now']],
      ['Diplomacy', ['Lock relations', 'Sign or end treaties', 'War, peace and ceasefire']],
      ['Military', ['Batch unit edits', 'Spawn units', 'Invincible units', 'No resupply needed', 'Fast movement', 'One-day construction', 'Instant reinforcement']],
      ['Technology', ['Grant technologies', 'Unlock unit designs']],
      ['Map', ['Map hex brush', 'Reveal the map']],
      ['Game-wide and tools', ['Freeze time', 'Multiplayer sync', 'Memory scanner']]
    ]
  };

  /* ---------- cover art: a small scene drawn from the game id (same id, same picture) ---------- */
  function hashStr(s) {
    var x = 2166136261;
    for (var i = 0; i < s.length; i++) { x ^= s.charCodeAt(i); x = Math.imul(x, 16777619); }
    return x >>> 0;
  }
  function rng(seed) {
    var a = seed || 1;
    return function () {
      a = (a + 0x6D2B79F5) | 0;
      var t = Math.imul(a ^ (a >>> 15), 1 | a);
      t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
      return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
  }
  function sv(tag, attrs, kids) {
    var el = document.createElementNS(SVGNS, tag);
    Object.keys(attrs || {}).forEach(function (k) { el.setAttribute(k, String(attrs[k])); });
    (kids || []).forEach(function (c) { if (c) el.appendChild(c); });
    return el;
  }
  var C = { navy: '#0A0E13', lift: '#0B0F14', accent: '#4DB0FF', hover: '#DCEEFF', text: '#F2F5F8', muted: '#A3AFBB', border: '#2A3440' };
  function f1(n) { return Math.round(n * 10) / 10; }
  function hexPath(cx, cy, r) {
    var d = '';
    for (var i = 0; i < 6; i++) {
      var a = Math.PI / 3 * i + Math.PI / 6;
      d += (i ? 'L' : 'M') + f1(cx + r * Math.cos(a)) + ' ' + f1(cy + r * Math.sin(a));
    }
    return d + 'Z';
  }
  var MOTIFS = {
    ridges: function (r, g) {
      var sunX = 60 + r() * 120, sunY = 70 + r() * 40;
      g.appendChild(sv('circle', { cx: f1(sunX), cy: f1(sunY), r: 22, fill: 'none', stroke: C.accent, 'stroke-opacity': 0.7, 'stroke-width': 1.5 }));
      for (var l = 0; l < 5; l++) {
        var base = 150 + l * 20, d = 'M0 ' + base, x = 0;
        while (x < 240) { x += 20 + r() * 30; d += ' L' + f1(Math.min(x, 240)) + ' ' + f1(base - r() * (46 - l * 6)); }
        d += ' L240 240 L0 240Z';
        var accent = l === 2;
        g.appendChild(sv('path', { d: d, fill: l === 4 ? C.navy : C.lift, 'fill-opacity': 0.55 + l * 0.1, stroke: accent ? C.accent : C.muted, 'stroke-opacity': accent ? 0.9 : 0.4, 'stroke-width': accent ? 1.5 : 1, 'stroke-linejoin': 'round' }));
      }
    },
    orbits: function (r, g) {
      var cx = 120, cy = 128, n = 3 + Math.floor(r() * 2);
      for (var i = 0; i < n; i++) {
        var rad = 30 + i * 22;
        g.appendChild(sv('circle', { cx: cx, cy: cy, r: rad, fill: 'none', stroke: C.muted, 'stroke-opacity': 0.4, 'stroke-dasharray': i % 2 ? '2 5' : 'none' }));
        var a = r() * Math.PI * 2;
        g.appendChild(sv('circle', { cx: f1(cx + rad * Math.cos(a)), cy: f1(cy + rad * Math.sin(a)), r: i === n - 1 ? 4 : 2.5, fill: i === n - 1 ? C.accent : C.text, 'fill-opacity': i === n - 1 ? 1 : 0.6 }));
      }
      g.appendChild(sv('circle', { cx: cx, cy: cy, r: 16, fill: C.lift, stroke: C.accent, 'stroke-opacity': 0.8, 'stroke-width': 1.5 }));
    },
    hexes: function (r, g) {
      var size = 17, w = size * Math.sqrt(3), lit = Math.floor(r() * 12);
      var k = 0;
      for (var row = 0; row < 5; row++) {
        for (var col = 0; col < 5; col++) {
          var cx = 32 + col * w + (row % 2 ? w / 2 : 0), cy = 64 + row * size * 1.5;
          var keep = r() > 0.28;
          if (!keep) continue;
          var on = k++ === lit;
          g.appendChild(sv('path', { d: hexPath(cx, cy, size - 2), fill: on ? C.accent : C.lift, 'fill-opacity': on ? 0.9 : 0.6, stroke: on ? C.hover : C.accent, 'stroke-opacity': on ? 1 : 0.45 }));
        }
      }
    },
    radar: function (r, g) {
      var cx = 120, cy = 210;
      for (var i = 1; i <= 4; i++) {
        g.appendChild(sv('path', { d: 'M' + (cx - i * 36) + ' ' + cy + 'A' + i * 36 + ' ' + i * 36 + ' 0 0 1 ' + (cx + i * 36) + ' ' + cy, fill: 'none', stroke: C.muted, 'stroke-opacity': 0.4 }));
      }
      var a = Math.PI * (1.15 + r() * 0.7);
      g.appendChild(sv('path', { d: 'M' + cx + ' ' + cy + 'L' + f1(cx + 150 * Math.cos(a)) + ' ' + f1(cy + 150 * Math.sin(a)), stroke: C.accent, 'stroke-width': 1.5 }));
      for (var b = 0; b < 4; b++) {
        var ba = Math.PI * (1.08 + r() * 0.84), bd = 30 + r() * 110;
        g.appendChild(sv('circle', { cx: f1(cx + bd * Math.cos(ba)), cy: f1(cy + bd * Math.sin(ba)), r: b ? 2.5 : 4, fill: b ? C.text : C.accent, 'fill-opacity': b ? 0.6 : 1 }));
      }
    },
    bars: function (r, g) {
      var n = 9, lit = Math.floor(r() * n);
      for (var i = 0; i < n; i++) {
        var bh = 40 + r() * 120, x = 30 + i * 21;
        g.appendChild(sv('rect', { x: x, y: f1(220 - bh), width: 13, height: f1(bh), rx: 2, fill: i === lit ? C.accent : C.lift, 'fill-opacity': i === lit ? 0.9 : 0.8, stroke: i === lit ? C.hover : C.border }));
      }
      g.appendChild(sv('path', { d: 'M24 220H216', stroke: C.muted, 'stroke-opacity': 0.4 }));
    },
    waves: function (r, g) {
      for (var l = 0; l < 4; l++) {
        var amp = 10 + r() * 18, per = 50 + r() * 40, ph = r() * 6, y0 = 90 + l * 34, d = '';
        for (var x = 0; x <= 240; x += 6) d += (x ? ' L' : 'M') + x + ' ' + f1(y0 + amp * Math.sin(x / per * Math.PI * 2 + ph));
        var on = l === 1;
        g.appendChild(sv('path', { d: d, fill: 'none', stroke: on ? C.accent : C.muted, 'stroke-opacity': on ? 0.95 : 0.4, 'stroke-width': on ? 1.8 : 1 }));
      }
    }
  };
  var MOTIF_NAMES = ['ridges', 'orbits', 'hexes', 'radar', 'bars', 'waves'];
  function coverArt(game) {
    if (COVERS[game.id]) return h('img', { class: 'cover-img', src: COVERS[game.id], alt: '', width: 240, height: 320, loading: 'lazy', decoding: 'async' });
    var seed = hashStr(game.id), r = rng(seed);
    var m = seed ^ (seed >>> 16); m = Math.imul(m, 0x7feb352d) >>> 0; m ^= m >>> 15; m = Math.imul(m, 0x846ca68b) >>> 0; m ^= m >>> 16;
    var motif = MOTIF_NAMES[(m >>> 0) % MOTIF_NAMES.length];
    var g = sv('g');
    MOTIFS[motif](r, g);
    var svg = sv('svg', { class: 'cover-svg', viewBox: '0 0 240 320', 'aria-hidden': 'true', focusable: 'false', preserveAspectRatio: 'xMidYMid slice' }, [
      sv('rect', { width: 240, height: 320, fill: C.navy }),
      g,
      sv('path', { d: 'M24 262H216M24 256v12M72 259v6M120 256v12M168 259v6M216 256v12', stroke: C.muted, 'stroke-opacity': 0.35 }),
      sv('path', { d: 'M24 290H' + (90 + Math.floor(r() * 90)), stroke: C.accent, 'stroke-opacity': 0.6, 'stroke-width': 2, 'stroke-linecap': 'round' }),
      sv('path', { d: 'M24 300H' + (60 + Math.floor(r() * 60)), stroke: C.muted, 'stroke-opacity': 0.35, 'stroke-width': 2, 'stroke-linecap': 'round' })
    ]);
    return svg;
  }
  function cover(game, cls) {
    var box = h('div', { class: 'game-cover' + (cls ? ' ' + cls : ''), 'aria-hidden': 'true' }, coverArt(game));
    if (game.stores && game.stores.steam) upgradeCover(box, game.stores.steam);
    return box;
  }

  function storesList(stores) {
    var out = [];
    if (stores && stores.steam) out.push('Steam');
    if (stores && stores.epic) out.push('Epic Games');
    if (stores && stores.gog) out.push('GOG');
    return out;
  }
  function storesText(stores) { return storesList(stores).join(', ') || 'Not listed'; }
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
  function cheatsText(g) {
    if (g.cheats === null) return 'Not listed';
    return g.cheats + (g.cheats === 1 ? ' cheat' : ' cheats');
  }
  function groupCheats(g) {
    var src = null;
    if (g.cheatGroups) src = Object.keys(g.cheatGroups).map(function (k) { return [k, Array.isArray(g.cheatGroups[k]) ? g.cheatGroups[k].map(String) : []]; });
    else if (GROUPS[g.id]) src = GROUPS[g.id];
    if (!src) return g.cheatNames.length ? [['', g.cheatNames]] : [];
    var left = g.cheatNames.slice(), out = [];
    src.forEach(function (grp) {
      var items = grp[1].filter(function (n) { var i = left.indexOf(n); if (i === -1) return false; left.splice(i, 1); return true; });
      if (items.length) out.push([grp[0], items]);
    });
    if (left.length) out.push(['Other', left]);
    return out;
  }
  function policyText(g) {
    if (g.multiplayer === 'plugin') {
      return ['Multiplayer is synced. An edit from any player is applied on every PC at the same moment, and every player sees it in the session log.',
        'Every player in the session runs Paradox' + (g.version ? ' with trainer ' + g.version : ' with the same trainer version') + '. Players on a different version are not synced' + (g.id === 'supremeruler2030' ? ': 1.1.0 does not sync with 1.0.0.' : '.')];
    }
    if (g.multiplayer === 'local') {
      return ['Cheats change only this PC. They are not sent to other players, so use them in single player, or in co-op when everyone has agreed to it.'];
    }
    return ['Single player only. Every cheat turns off while the game reports an online session.'];
  }
  function howTo(g) {
    if (g.status === 'legacy' && g.id === 'supremeruler2030') {
      return [
        ['Get the trainer', 'Download Paradox from the Downloads page and check its SHA-256 checksum.'],
        ['Run the launcher', 'Start ParadoxLauncher.exe. If the game is not running, it starts it through Steam and waits for the main menu.'],
        ['Open the menu', 'Load a scenario and press Insert in the game to show or hide the Paradox window.'],
        ['Playing together', 'Every player loads Paradox 1.1.0 with the launcher before starting or joining. Open Multiplayer sync and check that every player shows as Ready.']
      ];
    }
    if (g.status === 'legacy') {
      return [
        ['Get the trainer', 'Download it from the Downloads page and check its SHA-256 checksum.'],
        ['Run its launcher', 'This trainer still ships as its own launcher. Start it, then start the game.']
      ];
    }
    if (g.status === 'planned') {
      return [['Not released yet', 'This trainer is being built. It will appear in the Paradox library when it is ready.']];
    }
    return [
      ['Get Paradox', 'Download Paradox from the Downloads page and check its SHA-256 checksum.'],
      ['Start your game', 'Launch ' + g.name + ' the way you always do' + (storesList(g.stores).length ? ', from ' + storesList(g.stores).join(' or ') : '') + '.'],
      ['Pick your cheats', 'Paradox finds the game, checks your game version and shows the menu. Bind cheats to hotkeys, and turn a cheat off to put the game back.']
    ];
  }

  function factsList(g, cls) {
    var mp = MULTI[g.multiplayer];
    return h('dl', { class: cls },
      h('div', null, h('dt', { text: 'Trainer' }), h('dd', { text: g.version ? 'v' + g.version : 'Not released' })),
      h('div', null, h('dt', { text: 'Cheats' }), h('dd', { text: g.cheats === null ? 'Not listed' : String(g.cheats) })),
      h('div', null, h('dt', { text: 'Multiplayer' }), h('dd', { title: mp.tip, text: mp.short })));
  }
  function gameCard(g) {
    var st = STATUS[g.status];
    return h('li', { class: 'game', id: 'card-' + g.id, 'data-status': g.status, 'data-mp': g.multiplayer,
      'data-search': (g.name + ' ' + g.summary + ' ' + g.cheatNames.join(' ')).toLowerCase() },
      h('a', { class: 'game-link', href: '#' + g.id },
        cover(g),
        h('div', { class: 'game-body' },
          h('div', { class: 'game-title' }, h('h2', { text: g.name })),
          h('div', { class: 'game-tags' }, h('span', { class: 'badge ' + st.cls }, st.label), h('span', { class: 'mp mp-' + g.multiplayer, text: MULTI[g.multiplayer].short })),
          g.author ? h('p', { class: 'game-by', text: 'Trainer by ' + g.author }) : null,
          g.summary ? h('p', { class: 'game-summary', text: g.summary }) : null,
          factsList(g, 'game-facts'),
          h('span', { class: 'game-more' }, 'Cheats and details'))));
  }
  function comingNext() {
    return h('li', { class: 'game coming' },
      h('div', { class: 'coming-art', 'aria-hidden': 'true' }),
      h('div', { class: 'game-body' },
        h('h2', { text: 'More games are being added' }),
        h('p', { class: 'game-summary', text: 'New trainers appear here when they are tested against the game. The Paradox app also finds the games installed on your PC and shows which ones have a trainer.' })));
  }

  function detailView(g, all) {
    var st = STATUS[g.status], mp = MULTI[g.multiplayer];
    var groups = groupCheats(g);
    var stores = storesList(g.stores);
    var kv = h('dl', { class: 'kv detail-kv' },
      h('dt', { text: 'Trainer version' }), h('dd', { text: g.version ? 'v' + g.version : 'Not released' }),
      g.updated ? [h('dt', { text: 'Updated' }), h('dd', { text: fmtDate(g.updated) })] : null,
      g.author ? [h('dt', { text: 'Author' }), h('dd', { text: g.author })] : null,
      h('dt', { text: 'Cheats' }), h('dd', { text: cheatsText(g) }),
      h('dt', { text: 'Stores' }), h('dd', { text: stores.join(', ') || 'Not listed' }),
      g.process ? [h('dt', { text: 'Game process' }), h('dd', null, h('code', { text: g.process }))] : null);
    var idx = all.indexOf(g);
    var prev = all[(idx - 1 + all.length) % all.length], next = all[(idx + 1) % all.length];
    return h('article', { class: 'detail', 'aria-labelledby': 'detail-title' },
      h('div', { class: 'detail-nav' },
        h('a', { class: 'btn sm', href: '#all' }, 'All games'),
        all.length > 1 ? h('span', { class: 'detail-step' },
          h('a', { href: '#' + prev.id, 'aria-label': 'Previous game: ' + prev.name, text: 'Previous' }),
          h('a', { href: '#' + next.id, 'aria-label': 'Next game: ' + next.name, text: 'Next' })) : null),
      h('div', { class: 'detail-head' },
        cover(g, 'lg'),
        h('div', { class: 'detail-intro' },
          h('h2', { id: 'detail-title', tabindex: '-1', text: g.name }),
          h('div', { class: 'game-tags' }, h('span', { class: 'badge ' + st.cls }, st.label), h('span', { class: 'mp mp-' + g.multiplayer, text: mp.label })),
          g.author ? h('p', { class: 'game-by', text: 'Trainer by ' + g.author }) : null,
          g.summary ? h('p', { class: 'detail-summary', text: g.summary }) : null,
          kv)),
      h('div', { class: 'detail-grid' },
        h('section', { class: 'detail-cheats', 'aria-labelledby': 'detail-cheats-t' },
          h('h3', { id: 'detail-cheats-t', text: groups.length ? 'Cheats' : 'Cheats are not listed yet' }),
          groups.map(function (grp) {
            return h('div', { class: 'cheat-group' },
              grp[0] ? h('h4', null, h('span', { text: grp[0] }), h('span', { class: 'n', text: String(grp[1].length) })) : null,
              h('ul', { class: 'chips' }, grp[1].map(function (n) { return h('li', { text: n }); })));
          })),
        h('div', { class: 'detail-side' },
          h('section', { class: 'panel', 'aria-labelledby': 'detail-mp-t' },
            h('h3', { id: 'detail-mp-t', text: 'Multiplayer' }),
            policyText(g).map(function (p) { return h('p', { text: p }); }),
            h('p', { text: 'Games with anti-cheat are never supported, online or not.' })),
          h('section', { class: 'panel', 'aria-labelledby': 'detail-how-t' },
            h('h3', { id: 'detail-how-t', text: 'How to use' }),
            h('ol', { class: 'howto' }, howTo(g).map(function (s) { return h('li', null, h('b', { text: s[0] }), ' ', withKeys(s[1])); })),
            g.status !== 'planned' ? h('div', { class: 'btn-row' }, h('a', { class: 'btn primary', href: 'download.html' }, icon('download'), 'Download Paradox')) : null))));
  }
  /* Turns "Insert" and file names in a how-to step into keycaps and code. */
  function withKeys(text) {
    var out = [], re = /\b(Insert|ParadoxLauncher\.exe)\b/g, last = 0, m;
    while ((m = re.exec(text))) {
      if (m.index > last) out.push(text.slice(last, m.index));
      out.push(m[1] === 'Insert' ? h('kbd', { text: 'Insert' }) : h('code', { text: m[1] }));
      last = m.index + m[1].length;
    }
    out.push(text.slice(last));
    return out;
  }

  function chipGroup(label, key, options, onChange) {
    var wrap = h('div', { class: 'filter', role: 'group', 'aria-label': label });
    append(wrap, h('span', { class: 'filter-label', 'aria-hidden': 'true', text: label }));
    var buttons = options.map(function (o) {
      var b = h('button', { type: 'button', class: 'fchip', 'aria-pressed': o.value === '' ? 'true' : 'false', 'data-value': o.value },
        h('span', { text: o.label }), h('span', { class: 'n', text: String(o.count) }));
      b.addEventListener('click', function () {
        buttons.forEach(function (x) { x.setAttribute('aria-pressed', x === b ? 'true' : 'false'); });
        onChange(key, o.value);
      });
      return b;
    });
    append(wrap, buttons);
    return wrap;
  }
  function initGames(root) {
    var list = root.querySelector('[data-games-list]');
    var status = root.querySelector('[data-games-status]');
    var search = root.querySelector('[data-games-search]');
    var count = root.querySelector('[data-games-count]');
    var toolbar = root.querySelector('[data-games-toolbar]');
    var filters = root.querySelector('[data-games-filters]');
    var detail = root.querySelector('[data-games-detail]');
    var browse = root.querySelector('[data-games-browse]');
    var featured = document.querySelector('[data-featured]');
    clear(status);
    append(status, h('div', { class: 'loading', role: 'status' }, h('span', { class: 'spinner', 'aria-hidden': 'true' }), 'Loading the game list...'));
    getCatalog().then(function (res) {
      var games = normalize(res.data);
      clear(status);
      if (res.sample) {
        append(status, h('div', { class: 'note' }, icon('info'),
          h('span', null, h('b', null, 'Preview data. '), 'The live game catalog is not published yet, so this list comes from a sample file.')));
      }
      if (!games.length) {
        append(status, h('div', { class: 'panel' }, stateBlock('clock', 'No games listed yet', ['The catalog is empty right now. Check back soon.'])));
        return;
      }
      clear(list);
      games.forEach(function (g) { list.appendChild(gameCard(g)); });
      list.appendChild(comingNext());
      toolbar.hidden = false;

      var state = { status: '', mp: '' };
      function countBy(field, value) { return games.filter(function (g) { return g[field] === value; }).length; }
      var stOpts = [{ value: '', label: 'All', count: games.length }].concat(Object.keys(STATUS).filter(function (k) { return countBy('status', k); })
        .map(function (k) { return { value: k, label: STATUS[k].label, count: countBy('status', k) }; }));
      var mpOpts = [{ value: '', label: 'All', count: games.length }].concat(Object.keys(MULTI).filter(function (k) { return countBy('multiplayer', k); })
        .map(function (k) { return { value: k, label: MULTI[k].short, count: countBy('multiplayer', k) }; }));
      clear(filters);
      append(filters, [chipGroup('Status', 'status', stOpts, set), chipGroup('Multiplayer', 'mp', mpOpts, set)]);
      function set(key, value) { state[key] = value; apply(); }

      var updated = res.data && res.data.updated ? '. Catalog updated ' + fmtDate(res.data.updated) : '';
      function apply() {
        var q = search.value.trim().toLowerCase(), shown = 0;
        Array.prototype.forEach.call(list.children, function (li) {
          if (li.classList.contains('coming')) return;
          var hit = (!q || li.getAttribute('data-search').indexOf(q) !== -1) &&
            (!state.status || li.getAttribute('data-status') === state.status) &&
            (!state.mp || li.getAttribute('data-mp') === state.mp);
          li.hidden = !hit; if (hit) shown++;
        });
        count.textContent = shown === games.length ? games.length + (games.length === 1 ? ' game' : ' games') + updated
          : shown + ' of ' + games.length + ' games' + (shown ? '' : '. Clear the search or filters to see all');
      }
      search.addEventListener('input', apply);
      apply();

      var lastCard = null;
      function route(initial) {
        var id = decodeURIComponent(location.hash.slice(1));
        var g = games.filter(function (x) { return x.id === id; })[0];
        if (g) {
          clear(detail);
          append(detail, detailView(g, games));
          detail.hidden = false; browse.hidden = true;
          if (featured) featured.hidden = true;
          document.title = g.name + ' - Supported games - Paradox';
          lastCard = g.id;
          window.scrollTo(0, 0);
          var t = document.getElementById('detail-title');
          if (t) t.focus({ preventScroll: true });
          reveal(detail, true);
        } else {
          detail.hidden = true; clear(detail); browse.hidden = false;
          if (featured) featured.hidden = false;
          document.title = 'Supported games - Paradox';
          if (!initial && lastCard) {
            var card = document.getElementById('card-' + lastCard);
            var link = card && card.querySelector('a');
            if (link) { card.scrollIntoView({ block: 'center' }); link.focus({ preventScroll: true }); }
          }
          lastCard = null;
        }
      }
      window.addEventListener('hashchange', function () { route(false); });
      route(true);
      reveal(browse, true);
    }).catch(function (err) {
      clear(status);
      append(status, h('div', { class: 'panel' }, stateBlock('alert', 'Could not load the game list',
        [err && err.kind === 'missing' ? 'The game catalog is not published yet. Check back soon.' : 'The game catalog could not be read. Reload the page to try again.'])));
    });
  }
  function initGamesMini(el) {
    getCatalog().then(function (res) {
      if (res.sample) return; /* keep the static list rather than show sample data */
      var games = normalize(res.data);
      if (!games.length) return;
      clear(el);
      games.slice(0, 5).forEach(function (g) {
        var st = STATUS[g.status];
        el.appendChild(h('li', null, h('a', { class: 'mini-link', href: 'games.html#' + g.id }, cover(g), h('div', { class: 'info' },
          h('b', { text: g.name }),
          h('span', { text: (g.version ? 'Trainer v' + g.version + ', ' : '') + MULTI[g.multiplayer].short.toLowerCase() }),
          h('span', { class: 'badge ' + st.cls }, st.label)))));
      });
      el.appendChild(h('li', { class: 'more' }, h('span', null, 'More games are on the way')));
      reveal(el, true);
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
    /* covers written into the page: the featured game and the home page list */
    Array.prototype.forEach.call(document.querySelectorAll('img[data-steam-app]'), function (img) {
      upgradeCover(img, img.getAttribute('data-steam-app'));
    });
    var line = document.querySelector('[data-release-line]');
    if (line) initReleaseLine(line);
    var panel = document.querySelector('[data-release-panel]');
    if (panel) loadDownloads(panel);
    var games = document.querySelector('[data-games]');
    if (games) initGames(games);
    var mini = document.querySelector('[data-games-mini]');
    if (mini) initGamesMini(mini);
    var authors = document.querySelector('[data-credits-authors]');
    if (authors) initCreditsAuthors(authors);
    /* last, when the page has its final static layout */
    reveal(document, false);
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start);
  else start();
})();
