// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ URLs, location, navigation
function resolveURL(u) {
  u = String(u);
  if (/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(u)) return u;
  if (u.indexOf('//') === 0) return 'https:' + u;
  if (u.charAt(0) === '/') return 'https://dya.jp' + u;
  if (u.charAt(0) === '?') return BASE.replace(/[?#].*$/, '') + u;
  if (u.charAt(0) === '#' || u === '') return noHash(BASE) + u;
  var base = BASE.replace(/[?#].*$/, '').replace(/[^\/]*$/, '');
  var path = (base + u).replace(/^https:\/\/dya\.jp/, '');
  var parts = [];
  path.split('/').forEach(function (p, i) { if (p === '..') parts.pop(); else if (p !== '.' && (p !== '' || i === 0)) parts.push(p); });
  if (/\/$/.test(u)) parts.push('');
  return 'https://dya.jp' + parts.join('/');
}
// A stored game file for an https://dya.jp/d11/ URL, else null
function localPath(abs) {
  var m = /^https:\/\/dya\.jp\/d11\/([^?#]*)/i.exec(abs);
  if (!m) return null;
  var p;
  try { p = decodeURIComponent(m[1]); } catch (e) { return null; }   // malformed escapes name no file
  return p === '' ? 'index.html' : p;
}
function navigate(url) {
  var abs = resolveURL(url);
  if (/^javascript:/i.test(abs)) { try { indirectEval(decodeURIComponent(abs.slice(11))); } catch (e) { reportError(e); } return; }
  // a different fragment of this page is a navigation within the document (no reload)
  if (abs.indexOf('#') >= 0 && noHash(abs) === noHash(BASE)) {
    if (abs !== BASE) {
      var old = BASE;
      BASE = abs;
      setTimeout(function () { var ev = new Event('hashchange'); ev.oldURL = old; ev.newURL = abs; G.dispatchEvent(ev); }, 0);
    }
    return;
  }
  H.navigate(abs);
}
function URLParts(href) {
  var m = /^([a-zA-Z][a-zA-Z0-9+.-]*:)(?:\/\/(?:([^:@\/]*)(?::([^@\/]*))?@)?([^:\/?#]*)(?::(\d+))?)?([^?#]*)(\?[^#]*)?(#.*)?$/.exec(href) || [];
  return { protocol: m[1] || '', username: m[2] || '', password: m[3] || '', hostname: (m[4] || '').toLowerCase(), port: m[5] || '',
           pathname: m[6] || (m[4] !== undefined ? '/' : ''), search: m[7] && m[7] !== '?' ? m[7] : '', hash: m[8] && m[8] !== '#' ? m[8] : '' };
}
function URLSearchParams(init) {
  this._l = [];
  if (init && typeof init === 'object') { for (var k in init) this._l.push([k, String(init[k])]); return; }
  var s = String(init || '').replace(/^\?/, '');
  var self = this;
  if (s) s.split('&').forEach(function (p) {
    if (!p) return;
    var i = p.indexOf('=');
    var dec = function (x) { try { return decodeURIComponent(x.replace(/\+/g, ' ')); } catch (e) { return x; } };
    self._l.push(i < 0 ? [dec(p), ''] : [dec(p.slice(0, i)), dec(p.slice(i + 1))]);
  });
}
URLSearchParams.prototype.get = function (k) { for (var i = 0; i < this._l.length; i++) if (this._l[i][0] === k) return this._l[i][1]; return null; };
URLSearchParams.prototype.getAll = function (k) { return this._l.filter(function (p) { return p[0] === k; }).map(function (p) { return p[1]; }); };
URLSearchParams.prototype.has = function (k) { return this.get(k) !== null; };
URLSearchParams.prototype.set = function (k, v) { this.delete(k); this._l.push([k, String(v)]); };
URLSearchParams.prototype.append = function (k, v) { this._l.push([k, String(v)]); };
URLSearchParams.prototype.delete = function (k) { this._l = this._l.filter(function (p) { return p[0] !== k; }); };
URLSearchParams.prototype.forEach = function (f, t) { var s = this; this._l.forEach(function (p) { f.call(t, p[1], p[0], s); }); };
URLSearchParams.prototype.toString = function () { return this._l.map(function (p) { return encodeURIComponent(p[0]) + '=' + encodeURIComponent(p[1]); }).join('&'); };
G.URLSearchParams = URLSearchParams;
var blobStore = {}, blobSeq = 1;
function URL(u, base) {
  var href = base !== undefined ? resolveAgainst(String(u), String(base)) : String(u);
  if (!/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(href)) throw new TypeError("Failed to construct 'URL': Invalid URL");
  var p = URLParts(href);
  for (var k in p) this[k] = p[k];
  this.host = p.hostname + (p.port ? ':' + p.port : '');
  this.origin = p.protocol + '//' + this.host;
  this.searchParams = new URLSearchParams(p.search);
  this.href = href;
}
URL.prototype.toString = URL.prototype.toJSON = function () { return this.href; };
URL.createObjectURL = function (blob) { var u = 'blob:https://dya.jp/' + (blobSeq++) + '-' + Math.floor(Math.random() * 1e9).toString(16); blobStore[u] = blob; return u; };
URL.revokeObjectURL = function (u) { delete blobStore[u]; };
G.URL = G.webkitURL = URL;
function resolveAgainst(u, base) {
  if (/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(u)) return u;
  var b = URLParts(base);
  if (u.indexOf('//') === 0) return b.protocol + u;
  if (u.charAt(0) === '/') return b.protocol + '//' + b.hostname + (b.port ? ':' + b.port : '') + u;
  return base.replace(/[?#].*$/, '').replace(/[^\/]*$/, '') + u;
}

var loc = {};
(function () {
  var keys = ['protocol', 'host', 'hostname', 'port', 'pathname', 'search', 'hash', 'origin'];
  function part(k) {
    var p = URLParts(BASE);
    return k === 'host' ? p.hostname : k === 'port' ? '' : k === 'origin' ? 'https://dya.jp' : p[k];
  }
  function setPart(k, v) {
    v = String(v);
    if (k === 'hash') navigate('#' + v.replace(/^#/, ''));
    else if (k === 'search') navigate('?' + v.replace(/^\?/, ''));
    else if (k === 'pathname') navigate(v);
    else navigate(BASE);
  }
  keys.forEach(function (k) { Object.defineProperty(loc, k, { get: function () { return part(k); }, set: function (v) { setPart(k, v); }, enumerable: true }); });
  Object.defineProperty(loc, 'href', { get: function () { return BASE; }, set: function (v) { navigate(String(v)); }, enumerable: true });
  loc.assign = function (u) { navigate(String(u)); };
  loc.replace = function (u) { navigate(String(u)); };
  loc.reload = function () { H.navigate(BASE); };
  loc.toString = function () { return BASE; };
})();
Object.defineProperty(G, 'location', { get: function () { return loc; }, set: function (v) { navigate(String(v)); } });

G.open = function (u) { if (u !== undefined) navigate(String(u)); return null; };
G.close = function () {};
G.focus = function () {};
G.blur = function () {};
G.print = function () {};
G.alert = function (m) { H.dialog(0, m === undefined ? '' : String(m), null); };
G.confirm = function (m) { return H.dialog(1, m === undefined ? '' : String(m), null) !== null; };
G.prompt = function (m, d) { return H.dialog(2, m === undefined ? '' : String(m), d === undefined ? '' : String(d)); };
G.getComputedStyle = function (el) { return el.style; };
G.matchMedia = function () { return { matches: false, addListener: function () {}, removeListener: function () {} }; };
