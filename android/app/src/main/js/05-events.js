// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ events
function Event(type, init) {
  this.type = String(type);
  this.bubbles = !!(init && init.bubbles);
  this.cancelable = !!(init && init.cancelable);
  this.defaultPrevented = false;
  this.target = null;
  this.currentTarget = null;
  this.eventPhase = 0;
  this.timeStamp = H.now();
  this._stop = false;
  this._stopNow = false;
  this.isTrusted = false;
}
Event.prototype.preventDefault = function () { if (this.cancelable && !this._passive) this.defaultPrevented = true; };
Event.prototype.stopPropagation = function () { this._stop = true; };
Event.prototype.stopImmediatePropagation = function () { this._stop = this._stopNow = true; };
G.Event = Event;

function EventTarget() {}
EventTarget.prototype.addEventListener = function (type, fn, opt) {
  if (!fn) return;
  var capture = typeof opt === 'boolean' ? opt : !!(opt && opt.capture);
  var l = this.__ls || (this.__ls = {});
  var arr = l[type] || (l[type] = []);
  for (var i = 0; i < arr.length; i++) if (arr[i].fn === fn && arr[i].capture === capture) return;
  arr.push({ fn: fn, capture: capture, once: !!(opt && opt.once), passive: !!(opt && typeof opt === 'object' && opt.passive) });
};
EventTarget.prototype.removeEventListener = function (type, fn, opt) {
  var capture = typeof opt === 'boolean' ? opt : !!(opt && opt.capture);
  var arr = this.__ls && this.__ls[type];
  if (!arr) return;
  for (var i = 0; i < arr.length; i++) if (arr[i].fn === fn && arr[i].capture === capture) { arr.splice(i, 1); return; }
};
function invoke(node, ev, capturePhase) {
  ev.currentTarget = node;
  var arr = node.__ls && node.__ls[ev.type];
  if (arr) {
    arr = arr.slice();
    for (var i = 0; i < arr.length; i++) {
      var e = arr[i];
      if (ev.eventPhase !== 2 && e.capture !== capturePhase) continue;
      if (e.once) node.removeEventListener(ev.type, e.fn, e.capture);
      ev._passive = e.passive;
      try {
        if (typeof e.fn === 'function') e.fn.call(node, ev); else if (e.fn && e.fn.handleEvent) e.fn.handleEvent(ev);
      } catch (err) { reportError(err); }
      ev._passive = false;
      if (ev._stopNow) return;
    }
  }
  // on<type> handler attribute (bubble phase / at target)
  if (!capturePhase || ev.eventPhase === 2) {
    var h = node['on' + ev.type];
    if (typeof h === 'function') {
      try { var r = h.call(node, ev); if (r === false) ev.preventDefault(); } catch (err) { reportError(err); }
    }
  }
}
EventTarget.prototype.dispatchEvent = function (ev) {
  ev.target = this;
  var path = [];
  for (var n = this.parentNode; n; n = n.parentNode) path.push(n);
  if (this !== G && (this === document || path[path.length - 1] === document)) path.push(G);
  ev.eventPhase = 1;
  for (var i = path.length - 1; i >= 0 && !ev._stop; i--) invoke(path[i], ev, true);
  ev.eventPhase = 2;
  if (!ev._stop) { invoke(this, ev, true); }
  if (ev.bubbles) {
    ev.eventPhase = 3;
    for (var j = 0; j < path.length && !ev._stop; j++) invoke(path[j], ev, false);
  }
  ev.eventPhase = 0;
  ev.currentTarget = null;
  return !ev.defaultPrevented;
};
G.EventTarget = EventTarget;

// window is the global object
Object.getOwnPropertyNames(EventTarget.prototype).forEach(function (k) { if (k !== 'constructor') G[k] = EventTarget.prototype[k]; });
G.window = G; G.self = G; G.top = G; G.parent = G; G.frames = G; G.globalThis = G;

var errors = [];
function reportError(err) {
  var s = err && err.stack ? err.stack : String(err);
  if (BOOT.debug) H.log(2, 'Uncaught ' + s);   // like the WebView: page errors reach logcat in debug builds only
  errors.push(s);
  if (errors.length > 50) errors.shift();
  try { if (typeof G.onerror === 'function') G.onerror(String(err && err.message || err), BASE, 0, 0, err); } catch (e) { errors.push('onerror threw: ' + e); }
}
