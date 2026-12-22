// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ cookies
var cookies = {};
(function () {
  var c;
  // written by the runtime itself (Boot.loadCookies): if it does not parse, that is a bug to see
  try { c = JSON.parse(BOOT.cookies || '{}'); } catch (e) { reportError(e); return; }
  for (var k in c) cookies[k] = c[k];
})();
function cookieString() {
  var now = H.wallNow(), out = [];
  for (var k in cookies) {
    var c = cookies[k];
    if (c.e && c.e <= now) { delete cookies[k]; continue; }
    out.push(k === '' ? c.v : k + '=' + c.v);
  }
  return out.join('; ');
}
function setCookie(s) {
  var parts = s.split(';');
  var kv = parts.shift();
  var i = kv.indexOf('=');
  var name = i < 0 ? '' : kv.slice(0, i).trim(), value = i < 0 ? kv.trim() : kv.slice(i + 1).trim();
  var expires = 0, session = true;
  parts.forEach(function (p) {
    var j = p.indexOf('='), k = (j < 0 ? p : p.slice(0, j)).trim().toLowerCase(), v = j < 0 ? '' : p.slice(j + 1).trim();
    if (k === 'max-age') { var n = parseInt(v, 10); if (!isNaN(n)) { expires = n <= 0 ? 1 : H.wallNow() + n * 1000; session = false; } }
    else if (k === 'expires' && session) { var t = Date.parse(v); if (!isNaN(t)) { expires = t <= 0 ? 1 : t; session = false; } }
  });
  if (expires && expires <= H.wallNow()) delete cookies[name];
  else cookies[name] = { v: value, e: expires };
  saveCookiesSoon();
}
var cookieSaveQueued = false;
function saveCookiesSoon() {
  if (cookieSaveQueued) return;
  cookieSaveQueued = true;
  Promise.resolve().then(function () { cookieSaveQueued = false; H.saveCookies(JSON.stringify(cookies)); });
}
