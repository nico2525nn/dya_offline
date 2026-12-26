// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ timers / frames
var timers = {};           // id -> {fn, args, due, interval, nest}
var timerSeq = 0, timerNest = 0;
var timerHeap = [];        // simple sorted list of [due, seq, id]
function pushTimer(t) {
  var e = [t.due, ++timerSeq, t.id];
  var lo = 0, hi = timerHeap.length;
  while (lo < hi) { var mid = (lo + hi) >> 1; var m = timerHeap[mid]; if (m[0] < e[0] || (m[0] === e[0] && m[1] < e[1])) lo = mid + 1; else hi = mid; }
  timerHeap.splice(lo, 0, e);
  if (lo === 0) H.setWake(Math.max(0, t.due - H.now()));
}
var nextTimerId = 1;
function addTimer(fn, delay, args, interval) {
  delay = +delay || 0;
  if (delay < 0) delay = 0;
  var nest = timerNest + 1;
  if (nest > 5 && delay < 4) delay = 4;     // HTML clamp for deeply nested timers
  var id = nextTimerId++;
  var t = { id: id, fn: fn, args: args, delay: delay, due: H.now() + delay, interval: interval, nest: nest };
  timers[id] = t;
  pushTimer(t);
  return id;
}
G.setTimeout = function (fn, delay) { return addTimer(fn, delay, Array.prototype.slice.call(arguments, 2), false); };
G.setInterval = function (fn, delay) { return addTimer(fn, delay, Array.prototype.slice.call(arguments, 2), true); };
G.clearTimeout = G.clearInterval = function (id) { delete timers[id]; };
var indirectEval = eval;
function runTimers() {
  var now = H.now();
  var ran = 0;
  while (timerHeap.length && timerHeap[0][0] <= now && ran < 1000) {
    var e = timerHeap.shift();
    var t = timers[e[2]];
    if (!t || t.due !== e[0]) continue;
    if (!t.interval) delete timers[t.id];
    timerNest = t.nest;
    try {
      if (typeof t.fn === 'function') t.fn.apply(G, t.args); else indirectEval(String(t.fn));
    } catch (err) { reportError(err); }
    timerNest = 0;
    if (t.interval && timers[t.id]) { t.due = H.now() + Math.max(t.delay, t.nest > 5 ? 4 : 0); pushTimer(t); }
    ran++;
    microtasks();
    flush();
  }
  return timerHeap.length ? Math.max(0, timerHeap[0][0] - H.now()) : -1;
}
var rafList = [], rafSeq = 1, rafPending = false;
G.requestAnimationFrame = G.webkitRequestAnimationFrame = function (fn) {
  var id = rafSeq++;
  rafList.push({ id: id, fn: fn });
  if (!rafPending) { rafPending = true; H.requestFrame(); }
  return id;
};
G.cancelAnimationFrame = G.webkitCancelAnimationFrame = function (id) {
  for (var i = 0; i < rafList.length; i++) if (rafList[i].id === id) { rafList[i].fn = null; }
};
var lastFrameTs = 0;
var frameNo = 0, loaded = false;
// The game counts what it loads (gldt of gldt_mx): this frame is the first of the title with everything there.
function pageLoaded() {
  loaded = true;
  H.mark("frame loaded " + frameNo);
  setTimeoutInternal(H.loaded);   // when the frame is out
  // what the next start can use of this one, once the title has settled
  var keep = function () { if (H.keepCode(false)) addTimer(keep, 100, [], false); };
  addTimer(keep, 2000, [], false);
  // what the first match can have done for it (74-three-ahead.js, 74-rays.js)
  var ahead = function () { try { if (uploadAhead !== null && uploadAhead() || rehearse !== null && rehearse() || raysAhead()) addTimer(ahead, 150, [], false); } catch (e) { reportError(e); } };
  addTimer(ahead, 300, [], false);
}
function runFrame(ts) {
  if (++frameNo <= 3) H.mark("frame " + frameNo);
  if (!loaded && G.gldt_mx > 0 && G.gldt >= G.gldt_mx) pageLoaded();
  rafPending = false;
  lastFrameTs = ts;
  var list = rafList;
  rafList = [];
  for (var i = 0; i < list.length; i++) {
    if (!list[i].fn) continue;
    try { list[i].fn(ts); } catch (err) { reportError(err); }
    microtasks();
  }
  cursorFrameEnd();
  flush();
  if (rafList.length) { rafPending = true; return true; }
  return false;
}
function microtasks() {}   // V8 runs them at the end of each native task (explicit policy)

G.performance = { now: function () { return H.now(); }, timeOrigin: H.wallNow() - H.now(), mark: function () {}, measure: function () {} };
G.queueMicrotask = function (fn) { Promise.resolve().then(fn); };
