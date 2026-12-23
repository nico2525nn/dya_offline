// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ lifecycle and entry points
function fire(target, type) { target.dispatchEvent(new Event(type)); }
function start() {
  H.mark('start');
  var html = H.readText('m.html');
  if (html === null) { H.log(2, 'm.html missing'); return; }
  parseHTML(html, document, true);
  if (!document._body) { document._body = document.createElement('body'); (document._html || document).appendChild(document._body); }
  document.readyState = 'interactive';
  fire(document, 'readystatechange');
  H.mark('scripts done');
  var dcl = new Event('DOMContentLoaded', { bubbles: true });
  document.dispatchEvent(dcl);
  flush();
  // load fires once the images the markup references are in; the page has none, so next task
  setTimeoutInternal(function () {
    document.readyState = 'complete';
    fire(document, 'readystatechange');
    fire(G, 'load');
    flush();
  });
}
G.__rt = {
  start: function () { try { start(); } catch (e) { reportError(e); } flush(); },
  frame: function (ts) { return runFrame(ts); },
  timers: function () { var d = runTimers(); flush(); return d; },
  touch: function (type, arr, changed, time) { try { onTouch(type, arr, changed, time); } catch (e) { reportError(e); } flush(); },
  onHttp: function (id, status, headers, body) { try { onHttp(id, status, headers, body); } catch (e) { reportError(e); } flush(); },
  onImage: function (id, ok, w, h) { try { onImage(id, ok, w, h); } catch (e) { reportError(e); } flush(); },
  onWs: function (id, type, data) { try { onWs(id, type, data); } catch (e) { reportError(e); } flush(); },
  event: function (name, payload) {
    try {
      if (name === 'online' || name === 'offline') { var was = online; online = name === 'online'; if (was !== online) fire(G, name); }
      else if (name === 'audio') { var p = payload.split(','); var f = audioPending[+p[0]]; delete audioPending[+p[0]]; if (f) f(p[1] === '1'); }
      else if (name === 'visibility') { hidden = payload === 'hidden'; fire(document, 'visibilitychange'); if (hidden && loaded) H.keepCode(true); }
      else if (name === 'unload') { if (typeof G.onbeforeunload === 'function') G.onbeforeunload(new Event('beforeunload')); fire(G, 'unload'); }
      else if (name === 'resize') { needViewport(); var s = payload.split(','); VW = +s[0]; VH = +s[1]; markLayout(); fire(G, 'resize'); }
    } catch (e) { reportError(e); }
    flush();
  },
  onError: function (msg) { errors.push(msg); if (errors.length > 50) errors.shift(); },
  errors: errors,
  flush: flush
};
})();
