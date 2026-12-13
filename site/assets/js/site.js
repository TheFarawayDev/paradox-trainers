/* Paradox website: the live parts (latest release, game catalog). Release data comes from the
   GitHub releases API; the page shows only the files themselves, not the repository.
   Every page works without this script; it only fills in data. No dependencies, no tracking. */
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
    }).catch(function (err) { renderError(panel, err); });
  }

  /* ---------- games: catalog ---------- */
  var STATUS = {
    ready: { label: 'Ready', cls: 'good', order: 0 },
    beta: { label: 'Beta', cls: 'info', order: 1 },
    legacy: { label: 'Standalone launcher', cls: 'warn', order: 2 },
    planned: { label: 'Planned', cls: '', order: 3 }
  };
  var MULTI = {
    blocked: { label: 'Single player only', tip: 'Cheats turn off while the game is in an online session.' },
    local: { label: 'Single player / local only', tip: 'Cheats change this PC only and are not synced to other players.' },
    plugin: { label: 'Synced, all players need Paradox', tip: 'Each edit is applied on every PC. Every player in the session runs Paradox with the same trainer version.' }
  };
  function initials(name) {
    var words = String(name).replace(/[^A-Za-z0-9 ]/g, ' ').split(/\s+/).filter(function (w) { return w && !/^\d+$/.test(w); });
    if (!words.length) return '?';
    if (words.length === 1) return words[0].slice(0, 2).toUpperCase();
    return (words[0][0] + words[1][0]).toUpperCase();
  }
  function cover(game) {
    return h('div', { class: 'game-cover', 'aria-hidden': 'true', text: initials(game.name) });
  }
  function storesText(stores) {
    var out = [];
    if (stores && stores.steam) out.push('Steam');
    if (stores && stores.epic) out.push('Epic');
    if (stores && stores.gog) out.push('GOG');
    return out.join(', ') || 'Not listed';
  }
  function normalize(catalog) {
    var games = catalog && Array.isArray(catalog.games) ? catalog.games : [];
    return games.filter(function (g) { return g && typeof g === 'object' && g.name && !g.hidden; }).map(function (g) {
      var t = g.trainer && typeof g.trainer === 'object' ? g.trainer : {};
      return {
        id: String(g.id || g.name), name: String(g.name), summary: g.summary ? String(g.summary) : '',
        status: STATUS[g.status] ? g.status : 'planned', stores: g.stores || {}, path: g.path ? String(g.path) : '',
        version: t.version ? String(t.version) : '', updated: t.updated ? String(t.updated) : '',
        author: t.author ? String(t.author) : '',
        cheats: typeof t.cheats === 'number' ? t.cheats : (Array.isArray(g.cheat_names) ? g.cheat_names.length : null),
        categories: typeof t.categories === 'number' ? t.categories : null,
        multiplayer: MULTI[t.multiplayer] ? t.multiplayer : 'blocked',
        cheatNames: Array.isArray(g.cheat_names) ? g.cheat_names.map(String) : []
      };
    }).sort(function (a, b) {
      return STATUS[a.status].order - STATUS[b.status].order || a.name.localeCompare(b.name);
    });
  }
  function getCatalog() {
    if (!window.fetch) return Promise.reject({ kind: 'network' });
    function load(url) {
      return fetch(url, { cache: 'no-cache' }).then(function (res) {
        if (res.status === 404) return null;
        if (!res.ok) throw { kind: 'http', status: res.status };
        return res.json().catch(function () { throw { kind: 'format' }; });
      }, function () { throw { kind: 'network' }; });
    }
    return load('catalog.json').then(function (data) {
      if (data) return { data: data, sample: false };
      return load('catalog.sample.json').then(function (sample) {
        if (!sample) throw { kind: 'missing' };
        return { data: sample, sample: true };
      });
    });
  }
  function cheatsText(g) {
    if (g.cheats === null) return 'Not listed';
    var s = g.cheats + (g.cheats === 1 ? ' cheat' : ' cheats');
    if (g.categories) s += ' in ' + g.categories + (g.categories === 1 ? ' category' : ' categories');
    return s;
  }
  function gameCard(g) {
    var st = STATUS[g.status], mp = MULTI[g.multiplayer];
    var facts = h('dl', { class: 'game-facts' },
      h('div', null, h('dt', { text: 'Trainer' }), h('dd', { text: g.version ? 'v' + g.version + (g.updated ? ', ' + g.updated : '') : 'Not released' })),
      h('div', null, h('dt', { text: 'Cheats' }), h('dd', { text: cheatsText(g) })),
      h('div', null, h('dt', { text: 'Multiplayer' }), h('dd', { title: mp.tip, text: mp.label })),
      h('div', null, h('dt', { text: 'Store' }), h('dd', { text: storesText(g.stores) })));
    var notes = [];
    if (g.status === 'legacy') notes.push('This trainer ships as its own launcher for now, not yet inside the Paradox app.');
    if (g.multiplayer === 'plugin') notes.push('Multiplayer is synced: every player in the session must run Paradox with the same trainer version, so each edit is applied on every PC and nobody gets out of sync. Every edit is shown to all players.');
    return h('li', { class: 'game', 'data-name': g.name.toLowerCase(), 'data-status': g.status },
      cover(g),
      h('div', { class: 'game-body' },
        h('div', { class: 'game-title' }, h('h2', { text: g.name }), h('span', { class: 'badge ' + st.cls }, st.label)),
        g.author ? h('p', { class: 'game-by', text: 'Trainer by ' + g.author }) : null,
        g.summary ? h('p', { class: 'game-summary', text: g.summary }) : null,
        facts,
        g.cheatNames.length ? h('div', { class: 'game-cheats' },
          h('h3', { class: 'visually-hidden', text: 'Cheats in ' + g.name }),
          h('ul', { class: 'chips', 'aria-label': 'Cheats in ' + g.name }, g.cheatNames.map(function (n) { return h('li', { text: n }); }))) : null,
        notes.map(function (n) { return h('p', { class: 'game-note', text: n }); })));
  }
  function initGames(root) {
    var list = root.querySelector('[data-games-list]');
    var status = root.querySelector('[data-games-status]');
    var search = root.querySelector('[data-games-search]');
    var count = root.querySelector('[data-games-count]');
    var toolbar = root.querySelector('[data-games-toolbar]');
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
      toolbar.hidden = false;
      var updated = res.data && res.data.updated ? ', catalog updated ' + fmtDate(res.data.updated) : '';
      function apply() {
        var q = search.value.trim().toLowerCase(), shown = 0;
        Array.prototype.forEach.call(list.children, function (li) {
          var hit = !q || li.getAttribute('data-name').indexOf(q) !== -1 || li.textContent.toLowerCase().indexOf(q) !== -1;
          li.hidden = !hit; if (hit) shown++;
        });
        count.textContent = shown + ' of ' + games.length + (games.length === 1 ? ' game' : ' games') + updated;
      }
      search.addEventListener('input', apply);
      apply();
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
        el.appendChild(h('li', null, cover(g), h('div', { class: 'info' },
          h('b', { text: g.name }),
          h('span', { text: (g.version ? 'Trainer v' + g.version + ', ' : '') + cheatsText(g) }),
          h('span', { class: 'badge ' + st.cls }, st.label))));
      });
      el.appendChild(h('li', { class: 'more' }, h('span', null, 'More games are on the way')));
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

  /* ---------- start ---------- */
  function start() {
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
  }
  if (document.readyState === 'loading') document.addEventListener('DOMContentLoaded', start);
  else start();
})();
