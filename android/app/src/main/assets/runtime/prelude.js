// SPDX-License-Identifier: GPL-3.0-or-later
// Browser environment for the native runtime: the DOM/BOM subset the game and three.js r109 use
// (docs/native-runtime.md), built on the native __host object. Loads m.html like a browser:
// scripts in document order, then the body, then the load event.
(function () {
'use strict';
var H = __host;
var G = globalThis;
var BOOT = JSON.parse(__boot);
// the page's URL: m.html, with the query and fragment it was opened with
var BASE = typeof BOOT.url === 'string' && /^https:\/\/dya\.jp\/d11\/m\.html(?:[?#].*)?$/.test(BOOT.url) ? BOOT.url : 'https://dya.jp/d11/m.html';
function noHash(u) { return u.replace(/#.*$/, ''); }
var DPR = BOOT.dpr;
var VW = BOOT.width, VH = BOOT.height;        // viewport in CSS px

// ------------------------------------------------------------------ console
function fmt(args) {
  var out = [];
  for (var i = 0; i < args.length; i++) {
    var a = args[i];
    if (typeof a === 'string') out.push(a);
    else if (a instanceof Error) out.push(a.stack || String(a));
    else { try { out.push(typeof a === 'object' ? JSON.stringify(a) : String(a)); } catch (e) { out.push(String(a)); } }
  }
  return out.join(' ');
}
G.console = {
  log: function () { if (BOOT.debug) H.log(0, fmt(arguments)); },
  info: function () { if (BOOT.debug) H.log(0, fmt(arguments)); },
  debug: function () { if (BOOT.debug) H.log(0, fmt(arguments)); },
  warn: function () { if (BOOT.debug) H.log(1, fmt(arguments)); },
  error: function () { if (BOOT.debug) H.log(2, fmt(arguments)); },
  time: function () {}, timeEnd: function () {}, trace: function () {}, assert: function () {}, group: function () {}, groupEnd: function () {}
};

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
  try { if (typeof G.onerror === 'function') G.onerror(String(err && err.message || err), BASE, 0, 0, err); } catch (e) {}
}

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
function runFrame(ts) {
  rafPending = false;
  lastFrameTs = ts;
  var list = rafList;
  rafList = [];
  for (var i = 0; i < list.length; i++) {
    if (!list[i].fn) continue;
    try { list[i].fn(ts); } catch (err) { reportError(err); }
    microtasks();
  }
  flush();
  if (rafList.length) { rafPending = true; return true; }
  return false;
}
function microtasks() {}   // V8 runs them at the end of each native task (explicit policy)

G.performance = { now: function () { return H.now(); }, timeOrigin: H.wallNow() - H.now(), mark: function () {}, measure: function () {} };
G.queueMicrotask = function (fn) { Promise.resolve().then(fn); };

// ------------------------------------------------------------------ DOM
var docDirty = true;       // layout needs recomputing
function markLayout() { docDirty = true; }

function parsePx(v, ref) {
  if (v === undefined || v === null || v === '' || v === 'auto') return null;
  v = String(v).trim();
  if (/px$/.test(v)) return parseFloat(v);
  if (/%$/.test(v)) return ref == null ? null : parseFloat(v) * ref / 100;
  if (/vh$/.test(v)) return parseFloat(v) * VH / 100;
  if (/vw$/.test(v)) return parseFloat(v) * VW / 100;
  if (/^-?[\d.]+$/.test(v)) return parseFloat(v);
  return null;
}
function cssName(k) { return k.replace(/[A-Z]/g, function (c) { return '-' + c.toLowerCase(); }); }
function jsName(k) { return k.trim().toLowerCase().replace(/-([a-z])/g, function (m, c) { return c.toUpperCase(); }); }

function makeStyle(el) {
  var store = {};
  var api = {
    setProperty: function (k, v) { k = jsName(k); v = String(v); if (store[k] === v) return; store[k] = v; markLayout(); },
    getPropertyValue: function (k) { return store[jsName(k)] || ''; },
    removeProperty: function (k) { delete store[jsName(k)]; markLayout(); }
  };
  Object.defineProperty(api, 'cssText', {
    get: function () { return Object.keys(store).map(function (k) { return cssName(k) + ': ' + store[k] + ';'; }).join(' '); },
    set: function (v) {
      store = {};
      String(v).split(';').forEach(function (d) { var i = d.indexOf(':'); if (i > 0) store[jsName(d.slice(0, i))] = d.slice(i + 1).trim(); });
      markLayout();
    }
  });
  return new Proxy(api, {
    get: function (t, k) { if (k in t) return t[k]; return typeof k === 'string' ? (store[k] !== undefined ? store[k] : '') : undefined; },
    set: function (t, k, v) {
      if (k === 'cssText') { t.cssText = v; return true; }
      v = v === null || v === undefined ? '' : String(v);
      if (store[k] === v) return true;   // the same value: nothing to lay out again
      store[k] = v;
      markLayout();
      return true;
    },
    has: function (t, k) { return true; }
  });
}

// Named access on window: elements with an id are visible as globals (behind real globals)
var namedProps = Object.create(Object.getPrototypeOf(G));
Object.setPrototypeOf(G, namedProps);
function registerId(id) {
  if (!id || Object.prototype.hasOwnProperty.call(namedProps, id)) return;
  Object.defineProperty(namedProps, id, { get: function () { return document.getElementById(id) || undefined; }, configurable: true });
}
var nodeId = 1;
function Node() {}
Node.prototype = Object.create(EventTarget.prototype);
Node.prototype.constructor = Node;
Node.ELEMENT_NODE = 1; Node.TEXT_NODE = 3; Node.DOCUMENT_NODE = 9;
Node.prototype.appendChild = function (c) {
  if (c.parentNode) c.parentNode.removeChild(c);
  this.childNodes.push(c);
  c.parentNode = this;
  markLayout();
  return c;
};
Node.prototype.insertBefore = function (c, ref) {
  if (!ref) return this.appendChild(c);
  if (c.parentNode) c.parentNode.removeChild(c);
  var i = this.childNodes.indexOf(ref);
  this.childNodes.splice(i < 0 ? this.childNodes.length : i, 0, c);
  c.parentNode = this;
  markLayout();
  return c;
};
Node.prototype.removeChild = function (c) {
  var i = this.childNodes.indexOf(c);
  if (i >= 0) this.childNodes.splice(i, 1);
  c.parentNode = null;
  markLayout();
  return c;
};
Node.prototype.replaceChild = function (n, old) { this.insertBefore(n, old); return this.removeChild(old); };
Node.prototype.remove = function () { if (this.parentNode) this.parentNode.removeChild(this); };
Node.prototype.contains = function (n) { for (; n; n = n.parentNode) if (n === this) return true; return false; };
Node.prototype.hasChildNodes = function () { return this.childNodes.length > 0; };
Object.defineProperty(Node.prototype, 'firstChild', { get: function () { return this.childNodes[0] || null; } });
Object.defineProperty(Node.prototype, 'lastChild', { get: function () { return this.childNodes[this.childNodes.length - 1] || null; } });
Object.defineProperty(Node.prototype, 'children', { get: function () { return this.childNodes.filter(function (n) { return n.nodeType === 1; }); } });
Object.defineProperty(Node.prototype, 'parentElement', { get: function () { return this.parentNode && this.parentNode.nodeType === 1 ? this.parentNode : null; } });
Object.defineProperty(Node.prototype, 'ownerDocument', { get: function () { return document; } });
Object.defineProperty(Node.prototype, 'nextSibling', { get: function () { var p = this.parentNode; if (!p) return null; return p.childNodes[p.childNodes.indexOf(this) + 1] || null; } });
Object.defineProperty(Node.prototype, 'previousSibling', { get: function () { var p = this.parentNode; if (!p) return null; return p.childNodes[p.childNodes.indexOf(this) - 1] || null; } });
G.Node = Node;

function Text(s) { this.nodeType = 3; this.nodeName = '#text'; this.data = String(s); this.childNodes = []; this.parentNode = null; }
Text.prototype = Object.create(Node.prototype);
Object.defineProperty(Text.prototype, 'textContent', { get: function () { return this.data; }, set: function (v) { this.data = String(v); } });

function Element(tag) {
  this.nodeType = 1;
  this.tagName = this.nodeName = tag.toUpperCase();
  this.localName = tag.toLowerCase();
  this.childNodes = [];
  this.parentNode = null;
  this.attributes = {};
  this.style = makeStyle(this);
  this._uid = nodeId++;
}
Element.prototype = Object.create(Node.prototype);
Element.prototype.constructor = Element;
Element.prototype.setAttribute = function (k, v) {
  k = String(k).toLowerCase(); v = String(v);
  this.attributes[k] = v;
  if (k === 'style') this.style.cssText = v;
  else if (k === 'id') { this._id = v; registerId(v); }
  else if (k === 'class') this._cls = v;
  else if (this._attrHook) this._attrHook(k, v);
  markLayout();
};
Element.prototype.getAttribute = function (k) { k = String(k).toLowerCase(); if (k === 'style') return this.style.cssText; return k in this.attributes ? this.attributes[k] : null; };
Element.prototype.hasAttribute = function (k) { return String(k).toLowerCase() in this.attributes; };
Element.prototype.removeAttribute = function (k) { delete this.attributes[String(k).toLowerCase()]; markLayout(); };
Object.defineProperty(Element.prototype, 'id', { get: function () { return this._id || ''; }, set: function (v) { this._id = String(v); this.attributes.id = this._id; registerId(this._id); } });
Object.defineProperty(Element.prototype, 'className', { get: function () { return this._cls || ''; }, set: function (v) { this._cls = String(v); } });
Object.defineProperty(Element.prototype, 'classList', { get: function () {
  var el = this;
  function list() { return (el._cls || '').split(/\s+/).filter(Boolean); }
  return { add: function (c) { var l = list(); if (l.indexOf(c) < 0) l.push(c); el._cls = l.join(' '); markLayout(); },
           remove: function (c) { el._cls = list().filter(function (x) { return x !== c; }).join(' '); markLayout(); },
           contains: function (c) { return list().indexOf(c) >= 0; },
           toggle: function (c) { if (this.contains(c)) this.remove(c); else this.add(c); } };
} });
Object.defineProperty(Element.prototype, 'innerHTML', {
  get: function () { return ''; },
  set: function (html) {
    this.childNodes.forEach(function (c) { c.parentNode = null; });
    this.childNodes = [];
    parseHTML(String(html), this, false);
    markLayout();
  }
});
Object.defineProperty(Element.prototype, 'textContent', {
  get: function () { return this.childNodes.map(function (c) { return c.textContent; }).join(''); },
  set: function (v) { this.childNodes = []; this.appendChild(new Text(v)); }
});
Object.defineProperty(Element.prototype, 'innerText', Object.getOwnPropertyDescriptor(Element.prototype, 'textContent'));
Element.prototype.getElementsByTagName = function (tag) {
  tag = tag.toUpperCase();
  var out = [];
  walk(this, function (n) { if (n.nodeType === 1 && (tag === '*' || n.tagName === tag)) out.push(n); });
  return out;
};
Element.prototype.getElementsByClassName = function (c) { var out = []; walk(this, function (n) { if (n.nodeType === 1 && n.classList.contains(c)) out.push(n); }); return out; };
Element.prototype.querySelectorAll = function (sel) { return querySelectorAll(this, sel); };
Element.prototype.querySelector = function (sel) { return querySelectorAll(this, sel)[0] || null; };
Element.prototype.getBoundingClientRect = function () {
  flushLayout();
  var b = this._box || { x: 0, y: 0, w: 0, h: 0 };
  var sy = this._fixed ? 0 : scrollY;
  return { x: b.x, y: b.y - sy, left: b.x, top: b.y - sy, right: b.x + b.w, bottom: b.y - sy + b.h, width: b.w, height: b.h };
};
['offsetWidth', 'clientWidth', 'scrollWidth'].forEach(function (k) { Object.defineProperty(Element.prototype, k, { get: function () { flushLayout(); return Math.round(this._box ? this._box.w : 0); } }); });
['offsetHeight', 'clientHeight', 'scrollHeight'].forEach(function (k) { Object.defineProperty(Element.prototype, k, { get: function () { flushLayout(); return Math.round(this._box ? this._box.h : 0); } }); });
Object.defineProperty(Element.prototype, 'offsetLeft', { get: function () { flushLayout(); return Math.round(this._box ? this._box.x : 0); } });
Object.defineProperty(Element.prototype, 'offsetTop', { get: function () { flushLayout(); return Math.round(this._box ? this._box.y : 0); } });
Element.prototype.focus = function () {};
Element.prototype.blur = function () {};
Element.prototype.click = function () { this.dispatchEvent(new Event('click', { bubbles: true, cancelable: true })); };
Element.prototype.cloneNode = function () { var e = document.createElement(this.localName); for (var k in this.attributes) e.setAttribute(k, this.attributes[k]); return e; };
G.Element = G.HTMLElement = Element;
['HTMLDivElement', 'HTMLAnchorElement', 'HTMLBodyElement', 'HTMLHeadElement', 'HTMLHtmlElement', 'HTMLScriptElement', 'HTMLIFrameElement', 'HTMLSpanElement'].forEach(function (n) { G[n] = Element; });

function walk(n, f) { for (var i = 0; i < n.childNodes.length; i++) { f(n.childNodes[i]); walk(n.childNodes[i], f); } }
function matches(n, sel) {
  if (n.nodeType !== 1) return false;
  var m = /^([a-zA-Z0-9]*)(?:#([\w-]+))?(?:\.([\w-]+))?$/.exec(sel.trim());
  if (!m) return false;
  if (m[1] && n.tagName !== m[1].toUpperCase()) return false;
  if (m[2] && n.id !== m[2]) return false;
  if (m[3] && !n.classList.contains(m[3])) return false;
  return true;
}
function querySelectorAll(root, sel) {
  var out = [];
  var parts = String(sel).split(',');
  walk(root, function (n) { for (var i = 0; i < parts.length; i++) if (matches(n, parts[i])) { out.push(n); return; } });
  return out;
}

// ---- anchors
function Anchor() { Element.call(this, 'a'); }
Anchor.prototype = Object.create(Element.prototype);
Object.defineProperty(Anchor.prototype, 'href', { get: function () { return resolveURL(this.attributes.href || ''); }, set: function (v) { this.attributes.href = String(v); } });

// ---- images
var images = {};      // native image id -> element (for callbacks)
var imageSeq = 1;
function HTMLImageElement() {
  Element.call(this, 'img');
  this._src = '';
  this._complete = true;
  this._nw = 0; this._nh = 0;
  this.__imgId = undefined;
  this.crossOrigin = null;
  this.decoding = 'auto';
}
HTMLImageElement.prototype = Object.create(Element.prototype);
HTMLImageElement.prototype.constructor = HTMLImageElement;
Object.defineProperty(HTMLImageElement.prototype, 'src', {
  get: function () { return this._src ? resolveURL(this._src) : ''; },
  set: function (v) { this._src = String(v); this.attributes.src = this._src; loadImage(this); }
});
Object.defineProperty(HTMLImageElement.prototype, 'complete', { get: function () { return this._complete; } });
Object.defineProperty(HTMLImageElement.prototype, 'naturalWidth', { get: function () { return this._nw; } });
Object.defineProperty(HTMLImageElement.prototype, 'naturalHeight', { get: function () { return this._nh; } });
Object.defineProperty(HTMLImageElement.prototype, 'width', {
  get: function () { return 'width' in this.attributes ? parseInt(this.attributes.width, 10) || 0 : this._nw; },
  set: function (v) { this.attributes.width = String(v | 0); markLayout(); }
});
Object.defineProperty(HTMLImageElement.prototype, 'height', {
  get: function () { return 'height' in this.attributes ? parseInt(this.attributes.height, 10) || 0 : this._nh; },
  set: function (v) { this.attributes.height = String(v | 0); markLayout(); }
});
HTMLImageElement.prototype._attrHook = function (k, v) { if (k === 'src') { this._src = v; loadImage(this); } };
HTMLImageElement.prototype.decode = function () { var self = this; return new Promise(function (res, rej) { if (self._complete && self._nw) res(); else { self.addEventListener('load', function () { res(); }); self.addEventListener('error', function () { rej(new Error('decode')); }); } }); };
function Image(w, h) { var img = new HTMLImageElement(); if (w !== undefined) img.width = w; if (h !== undefined) img.height = h; return img; }
Image.prototype = HTMLImageElement.prototype;
G.HTMLImageElement = HTMLImageElement;
G.Image = Image;

function fireLater(target, type) {
  setTimeoutInternal(function () { target.dispatchEvent(new Event(type)); });
}
// internal tasks that do not count as page timers' nesting
function setTimeoutInternal(fn) { var t = timerNest; timerNest = 0; addTimer(fn, 0, [], false); timerNest = t; }

function loadImage(img) {
  var url = img._src;
  var gen = (img._gen = (img._gen || 0) + 1);
  if (img.__imgId !== undefined) { H.imageFree(img.__imgId); img.__imgId = undefined; }
  img._nw = img._nh = 0;
  if (!url) { img._complete = true; return; }
  img._complete = false;
  var bytes = null;
  var abs = resolveURL(url);
  if (abs.indexOf('blob:') === 0) { var b = blobStore[abs]; bytes = b ? b._bytes : null; }
  else if (abs.indexOf('data:') === 0) { bytes = dataURLBytes(abs); }
  else { var rel = localPath(abs); bytes = rel !== null ? H.readBinary(rel) : null; }
  if (!bytes) { setTimeoutInternal(function () { if (img._gen !== gen) return; img._complete = true; img.dispatchEvent(new Event('error')); }); return; }
  var id = imageSeq++;
  images[id] = { img: img, gen: gen };
  H.decodeImage(id, bytes);
}
function onImage(id, ok, w, h) {
  var rec = images[id];
  delete images[id];
  if (!rec) { if (ok) H.imageFree(id); return; }
  var img = rec.img;
  if (img._gen !== rec.gen) { if (ok) H.imageFree(id); return; }
  img._complete = true;
  if (ok) { img.__imgId = id; img._nw = w; img._nh = h; markLayout(); repaintOverlay = true; }
  img.dispatchEvent(new Event(ok ? 'load' : 'error'));
}

// ---- canvases
// a canvas element nobody references any more (its context keeps it alive through .canvas) frees
// its bitmap and context, as a browser's garbage collector would
var canvasRegistry = typeof FinalizationRegistry === 'function' ? new FinalizationRegistry(function (id) { H.canvasFree(id); }) : null;
function HTMLCanvasElement() {
  Element.call(this, 'canvas');
  this.__canvasId = H.canvasCreate();
  this._w = 300; this._h = 150;
  this._ctx = null; this._kind = null;
  if (canvasRegistry) canvasRegistry.register(this, this.__canvasId);
}
HTMLCanvasElement.prototype = Object.create(Element.prototype);
HTMLCanvasElement.prototype.constructor = HTMLCanvasElement;
Object.defineProperty(HTMLCanvasElement.prototype, 'width', {
  get: function () { return this._w; },
  set: function (v) { v = Math.max(0, v >>> 0 === v ? v : (parseInt(v, 10) || 0)); this._w = v; this.attributes.width = String(v); H.canvasSize(this.__canvasId, this._w, this._h); markLayout(); }
});
Object.defineProperty(HTMLCanvasElement.prototype, 'height', {
  get: function () { return this._h; },
  set: function (v) { v = Math.max(0, v >>> 0 === v ? v : (parseInt(v, 10) || 0)); this._h = v; this.attributes.height = String(v); H.canvasSize(this.__canvasId, this._w, this._h); markLayout(); }
});
HTMLCanvasElement.prototype._attrHook = function (k, v) {
  if (k === 'width') this.width = parseInt(v, 10) || 0;
  else if (k === 'height') this.height = parseInt(v, 10) || 0;
};
HTMLCanvasElement.prototype.getContext = function (kind, attrs) {
  kind = String(kind);
  if (kind === 'experimental-webgl') kind = 'webgl';
  if (this._ctx) return this._kind === kind ? this._ctx : null;
  if (kind !== '2d' && kind !== 'webgl') return null;
  if (!H.getContext(this.__canvasId, kind)) return null;
  this._kind = kind;
  if (kind === '2d') { this._ctx = H.context2d(this.__canvasId); }
  else {
    this._ctx = H.webglContext(this.__canvasId);
    this._glAttrs = { alpha: !(attrs && attrs.alpha === false) ? true : false, antialias: attrs ? attrs.antialias !== false : true,
                      depth: true, stencil: !!(attrs && attrs.stencil), premultipliedAlpha: !(attrs && attrs.premultipliedAlpha === false),
                      preserveDrawingBuffer: !!(attrs && attrs.preserveDrawingBuffer), powerPreference: (attrs && attrs.powerPreference) || 'default',
                      failIfMajorPerformanceCaveat: false, desynchronized: false, xrCompatible: false };
    H.webglSetAlpha(this.__canvasId, this._glAttrs.alpha);
  }
  defineConst(this._ctx, 'canvas', this);
  markLayout();
  return this._ctx;
};
HTMLCanvasElement.prototype.toDataURL = function () { return 'data:,'; };
HTMLCanvasElement.prototype.toBlob = function (cb) { setTimeoutInternal(function () { cb(null); }); };
G.HTMLCanvasElement = HTMLCanvasElement;
function OffscreenCanvas(w, h) { var c = new HTMLCanvasElement(); c.width = w; c.height = h; return c; }
G.OffscreenCanvas = OffscreenCanvas;
function ImageBitmap() {}
G.ImageBitmap = ImageBitmap;
function defineConst(o, k, v) { Object.defineProperty(o, k, { value: v, configurable: true }); }

// Context classes (instanceof checks) and WebGL constants
G.CanvasRenderingContext2D = H.CanvasRenderingContext2D;
G.WebGLRenderingContext = H.WebGLRenderingContext;
// WebGL 1 constants (names and values from the WebGL 1.0 specification)
var GLC={DEPTH_BUFFER_BIT:256,STENCIL_BUFFER_BIT:1024,COLOR_BUFFER_BIT:16384,POINTS:0,LINES:1,LINE_LOOP:2,LINE_STRIP:3,TRIANGLES:4,TRIANGLE_STRIP:5,TRIANGLE_FAN:6,ZERO:0,ONE:1,SRC_COLOR:768,ONE_MINUS_SRC_COLOR:769,SRC_ALPHA:770,ONE_MINUS_SRC_ALPHA:771,DST_ALPHA:772,ONE_MINUS_DST_ALPHA:773,DST_COLOR:774,ONE_MINUS_DST_COLOR:775,SRC_ALPHA_SATURATE:776,FUNC_ADD:32774,BLEND_EQUATION:32777,BLEND_EQUATION_RGB:32777,BLEND_EQUATION_ALPHA:34877,FUNC_SUBTRACT:32778,FUNC_REVERSE_SUBTRACT:32779,BLEND_DST_RGB:32968,BLEND_SRC_RGB:32969,BLEND_DST_ALPHA:32970,BLEND_SRC_ALPHA:32971,CONSTANT_COLOR:32769,ONE_MINUS_CONSTANT_COLOR:32770,CONSTANT_ALPHA:32771,ONE_MINUS_CONSTANT_ALPHA:32772,BLEND_COLOR:32773,ARRAY_BUFFER:34962,ELEMENT_ARRAY_BUFFER:34963,ARRAY_BUFFER_BINDING:34964,ELEMENT_ARRAY_BUFFER_BINDING:34965,STREAM_DRAW:35040,STATIC_DRAW:35044,DYNAMIC_DRAW:35048,BUFFER_SIZE:34660,BUFFER_USAGE:34661,CURRENT_VERTEX_ATTRIB:34342,FRONT:1028,BACK:1029,FRONT_AND_BACK:1032,TEXTURE_2D:3553,CULL_FACE:2884,BLEND:3042,DITHER:3024,STENCIL_TEST:2960,DEPTH_TEST:2929,SCISSOR_TEST:3089,POLYGON_OFFSET_FILL:32823,SAMPLE_ALPHA_TO_COVERAGE:32926,SAMPLE_COVERAGE:32928,NO_ERROR:0,INVALID_ENUM:1280,INVALID_VALUE:1281,INVALID_OPERATION:1282,OUT_OF_MEMORY:1285,CW:2304,CCW:2305,LINE_WIDTH:2849,ALIASED_POINT_SIZE_RANGE:33901,ALIASED_LINE_WIDTH_RANGE:33902,CULL_FACE_MODE:2885,FRONT_FACE:2886,DEPTH_RANGE:2928,DEPTH_WRITEMASK:2930,DEPTH_CLEAR_VALUE:2931,DEPTH_FUNC:2932,STENCIL_CLEAR_VALUE:2961,STENCIL_FUNC:2962,STENCIL_FAIL:2964,STENCIL_PASS_DEPTH_FAIL:2965,STENCIL_PASS_DEPTH_PASS:2966,STENCIL_REF:2967,STENCIL_VALUE_MASK:2963,STENCIL_WRITEMASK:2968,STENCIL_BACK_FUNC:34816,STENCIL_BACK_FAIL:34817,STENCIL_BACK_PASS_DEPTH_FAIL:34818,STENCIL_BACK_PASS_DEPTH_PASS:34819,STENCIL_BACK_REF:36003,STENCIL_BACK_VALUE_MASK:36004,STENCIL_BACK_WRITEMASK:36005,VIEWPORT:2978,SCISSOR_BOX:3088,COLOR_CLEAR_VALUE:3106,COLOR_WRITEMASK:3107,UNPACK_ALIGNMENT:3317,PACK_ALIGNMENT:3333,MAX_TEXTURE_SIZE:3379,MAX_VIEWPORT_DIMS:3386,SUBPIXEL_BITS:3408,RED_BITS:3410,GREEN_BITS:3411,BLUE_BITS:3412,ALPHA_BITS:3413,DEPTH_BITS:3414,STENCIL_BITS:3415,POLYGON_OFFSET_UNITS:10752,POLYGON_OFFSET_FACTOR:32824,TEXTURE_BINDING_2D:32873,SAMPLE_BUFFERS:32936,SAMPLES:32937,SAMPLE_COVERAGE_VALUE:32938,SAMPLE_COVERAGE_INVERT:32939,COMPRESSED_TEXTURE_FORMATS:34467,DONT_CARE:4352,FASTEST:4353,NICEST:4354,GENERATE_MIPMAP_HINT:33170,BYTE:5120,UNSIGNED_BYTE:5121,SHORT:5122,UNSIGNED_SHORT:5123,INT:5124,UNSIGNED_INT:5125,FLOAT:5126,DEPTH_COMPONENT:6402,ALPHA:6406,RGB:6407,RGBA:6408,LUMINANCE:6409,LUMINANCE_ALPHA:6410,UNSIGNED_SHORT_4_4_4_4:32819,UNSIGNED_SHORT_5_5_5_1:32820,UNSIGNED_SHORT_5_6_5:33635,FRAGMENT_SHADER:35632,VERTEX_SHADER:35633,MAX_VERTEX_ATTRIBS:34921,MAX_VERTEX_UNIFORM_VECTORS:36347,MAX_VARYING_VECTORS:36348,MAX_COMBINED_TEXTURE_IMAGE_UNITS:35661,MAX_VERTEX_TEXTURE_IMAGE_UNITS:35660,MAX_TEXTURE_IMAGE_UNITS:34930,MAX_FRAGMENT_UNIFORM_VECTORS:36349,SHADER_TYPE:35663,DELETE_STATUS:35712,LINK_STATUS:35714,VALIDATE_STATUS:35715,ATTACHED_SHADERS:35717,ACTIVE_UNIFORMS:35718,ACTIVE_ATTRIBUTES:35721,SHADING_LANGUAGE_VERSION:35724,CURRENT_PROGRAM:35725,NEVER:512,LESS:513,EQUAL:514,LEQUAL:515,GREATER:516,NOTEQUAL:517,GEQUAL:518,ALWAYS:519,KEEP:7680,REPLACE:7681,INCR:7682,DECR:7683,INVERT:5386,INCR_WRAP:34055,DECR_WRAP:34056,VENDOR:7936,RENDERER:7937,VERSION:7938,NEAREST:9728,LINEAR:9729,NEAREST_MIPMAP_NEAREST:9984,LINEAR_MIPMAP_NEAREST:9985,NEAREST_MIPMAP_LINEAR:9986,LINEAR_MIPMAP_LINEAR:9987,TEXTURE_MAG_FILTER:10240,TEXTURE_MIN_FILTER:10241,TEXTURE_WRAP_S:10242,TEXTURE_WRAP_T:10243,TEXTURE:5890,TEXTURE_CUBE_MAP:34067,TEXTURE_BINDING_CUBE_MAP:34068,TEXTURE_CUBE_MAP_POSITIVE_X:34069,TEXTURE_CUBE_MAP_NEGATIVE_X:34070,TEXTURE_CUBE_MAP_POSITIVE_Y:34071,TEXTURE_CUBE_MAP_NEGATIVE_Y:34072,TEXTURE_CUBE_MAP_POSITIVE_Z:34073,TEXTURE_CUBE_MAP_NEGATIVE_Z:34074,MAX_CUBE_MAP_TEXTURE_SIZE:34076,TEXTURE0:33984,TEXTURE1:33985,TEXTURE2:33986,TEXTURE3:33987,TEXTURE4:33988,TEXTURE5:33989,TEXTURE6:33990,TEXTURE7:33991,TEXTURE8:33992,TEXTURE9:33993,TEXTURE10:33994,TEXTURE11:33995,TEXTURE12:33996,TEXTURE13:33997,TEXTURE14:33998,TEXTURE15:33999,TEXTURE16:34000,TEXTURE17:34001,TEXTURE18:34002,TEXTURE19:34003,TEXTURE20:34004,TEXTURE21:34005,TEXTURE22:34006,TEXTURE23:34007,TEXTURE24:34008,TEXTURE25:34009,TEXTURE26:34010,TEXTURE27:34011,TEXTURE28:34012,TEXTURE29:34013,TEXTURE30:34014,TEXTURE31:34015,ACTIVE_TEXTURE:34016,REPEAT:10497,CLAMP_TO_EDGE:33071,MIRRORED_REPEAT:33648,FLOAT_VEC2:35664,FLOAT_VEC3:35665,FLOAT_VEC4:35666,INT_VEC2:35667,INT_VEC3:35668,INT_VEC4:35669,BOOL:35670,BOOL_VEC2:35671,BOOL_VEC3:35672,BOOL_VEC4:35673,FLOAT_MAT2:35674,FLOAT_MAT3:35675,FLOAT_MAT4:35676,SAMPLER_2D:35678,SAMPLER_CUBE:35680,VERTEX_ATTRIB_ARRAY_ENABLED:34338,VERTEX_ATTRIB_ARRAY_SIZE:34339,VERTEX_ATTRIB_ARRAY_STRIDE:34340,VERTEX_ATTRIB_ARRAY_TYPE:34341,VERTEX_ATTRIB_ARRAY_NORMALIZED:34922,VERTEX_ATTRIB_ARRAY_POINTER:34373,VERTEX_ATTRIB_ARRAY_BUFFER_BINDING:34975,IMPLEMENTATION_COLOR_READ_TYPE:35738,IMPLEMENTATION_COLOR_READ_FORMAT:35739,COMPILE_STATUS:35713,LOW_FLOAT:36336,MEDIUM_FLOAT:36337,HIGH_FLOAT:36338,LOW_INT:36339,MEDIUM_INT:36340,HIGH_INT:36341,FRAMEBUFFER:36160,RENDERBUFFER:36161,RGBA4:32854,RGB5_A1:32855,RGB565:36194,DEPTH_COMPONENT16:33189,STENCIL_INDEX8:36168,DEPTH_STENCIL:34041,RENDERBUFFER_WIDTH:36162,RENDERBUFFER_HEIGHT:36163,RENDERBUFFER_INTERNAL_FORMAT:36164,RENDERBUFFER_RED_SIZE:36176,RENDERBUFFER_GREEN_SIZE:36177,RENDERBUFFER_BLUE_SIZE:36178,RENDERBUFFER_ALPHA_SIZE:36179,RENDERBUFFER_DEPTH_SIZE:36180,RENDERBUFFER_STENCIL_SIZE:36181,FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE:36048,FRAMEBUFFER_ATTACHMENT_OBJECT_NAME:36049,FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL:36050,FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE:36051,COLOR_ATTACHMENT0:36064,DEPTH_ATTACHMENT:36096,STENCIL_ATTACHMENT:36128,DEPTH_STENCIL_ATTACHMENT:33306,NONE:0,FRAMEBUFFER_COMPLETE:36053,FRAMEBUFFER_INCOMPLETE_ATTACHMENT:36054,FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT:36055,FRAMEBUFFER_INCOMPLETE_DIMENSIONS:36057,FRAMEBUFFER_UNSUPPORTED:36061,FRAMEBUFFER_BINDING:36006,RENDERBUFFER_BINDING:36007,MAX_RENDERBUFFER_SIZE:34024,INVALID_FRAMEBUFFER_OPERATION:1286,UNPACK_FLIP_Y_WEBGL:37440,UNPACK_PREMULTIPLY_ALPHA_WEBGL:37441,CONTEXT_LOST_WEBGL:37442,UNPACK_COLORSPACE_CONVERSION_WEBGL:37443,BROWSER_DEFAULT_WEBGL:37444,RGB8:32849,RGBA8:32856};
(function () {
  var p = H.WebGLRenderingContext.prototype;
  for (var k in GLC) { Object.defineProperty(p, k, { value: GLC[k] }); Object.defineProperty(H.WebGLRenderingContext, k, { value: GLC[k] }); }
  p.getContextAttributes = function () { return this.canvas ? this.canvas._glAttrs : null; };
  Object.defineProperty(p, 'drawingBufferWidth', { get: function () { return this.canvas ? this.canvas._w : 0; } });
  Object.defineProperty(p, 'drawingBufferHeight', { get: function () { return this.canvas ? this.canvas._h : 0; } });
})();
['WebGLBuffer', 'WebGLTexture', 'WebGLProgram', 'WebGLShader', 'WebGLFramebuffer', 'WebGLRenderbuffer', 'WebGLUniformLocation', 'WebGLActiveInfo', 'WebGLShaderPrecisionFormat'].forEach(function (n) { G[n] = function () {}; });

// ---- document
function Document() {
  this.nodeType = 9;
  this.nodeName = '#document';
  this.childNodes = [];
  this.parentNode = null;
  this.readyState = 'loading';
  this.ontouchstart = null; this.ontouchend = null; this.ontouchmove = null; this.ontouchcancel = null;
}
Document.prototype = Object.create(Node.prototype);
Document.prototype.createElement = function (tag) {
  tag = String(tag).toLowerCase();
  if (tag === 'canvas') return new HTMLCanvasElement();
  if (tag === 'img') return new HTMLImageElement();
  if (tag === 'a') return new Anchor();
  return new Element(tag);
};
Document.prototype.createElementNS = function (ns, tag) { return this.createElement(tag); };
Document.prototype.createTextNode = function (s) { return new Text(s); };
Document.prototype.createDocumentFragment = function () { return new Element('#fragment'); };
Document.prototype.createEvent = function () { var e = new Event(''); e.initEvent = function (t, b, c) { this.type = t; this.bubbles = b; this.cancelable = c; }; return e; };
Document.prototype.getElementById = function (id) { var r = null; walk(this, function (n) { if (!r && n.nodeType === 1 && n.id === String(id)) r = n; }); return r; };
Document.prototype.getElementsByTagName = Element.prototype.getElementsByTagName;
Document.prototype.getElementsByClassName = Element.prototype.getElementsByClassName;
Document.prototype.querySelector = Element.prototype.querySelector;
Document.prototype.querySelectorAll = Element.prototype.querySelectorAll;
Document.prototype.hasFocus = function () { return true; };
Document.prototype.elementFromPoint = function (x, y) { return hitTest(x, y); };
Object.defineProperty(Document.prototype, 'documentElement', { get: function () { return this.childNodes[0] || null; } });
Object.defineProperty(Document.prototype, 'head', { get: function () { return this._head || null; } });
Object.defineProperty(Document.prototype, 'body', { get: function () { return this._body || null; } });
Object.defineProperty(Document.prototype, 'cookie', { get: function () { return cookieString(); }, set: function (v) { setCookie(String(v)); } });
Object.defineProperty(Document.prototype, 'domain', { get: function () { return 'dya.jp'; }, set: function () {} });
Object.defineProperty(Document.prototype, 'URL', { get: function () { return BASE; } });
Object.defineProperty(Document.prototype, 'documentURI', { get: function () { return BASE; } });
Object.defineProperty(Document.prototype, 'referrer', { get: function () { return ''; } });
Object.defineProperty(Document.prototype, 'visibilityState', { get: function () { return hidden ? 'hidden' : 'visible'; } });
Object.defineProperty(Document.prototype, 'hidden', { get: function () { return hidden; } });
Object.defineProperty(Document.prototype, 'location', { get: function () { return G.location; }, set: function (v) { navigate(String(v)); } });
Document.prototype.title = 'ダイナマイト野球';
Document.prototype.charset = Document.prototype.characterSet = 'UTF-8';
Document.prototype.compatMode = 'CSS1Compat';
var hidden = false;
var document = new Document();
G.document = document;
G.Document = G.HTMLDocument = Document;

// ------------------------------------------------------------------ HTML loading
var VOID = { area: 1, base: 1, br: 1, col: 1, embed: 1, hr: 1, img: 1, input: 1, link: 1, meta: 1, source: 1, track: 1, wbr: 1 };
function parseAttrs(s) {
  var out = {};
  var re = /([^\s=\/>]+)(?:\s*=\s*(?:"([^"]*)"|'([^']*)'|([^\s>]+)))?/g, m;
  while ((m = re.exec(s))) out[m[1].toLowerCase()] = m[2] !== undefined ? m[2] : m[3] !== undefined ? m[3] : m[4] !== undefined ? m[4] : '';
  return out;
}
var cssRules = {};   // tag -> {prop: value} from the page's <style> blocks (simple selectors only)
function parseCSS(text) {
  text = text.replace(/\/\*[\s\S]*?\*\//g, '').replace(/<!--|-->/g, '');
  var re = /([^{}]+)\{([^}]*)\}/g, m;
  while ((m = re.exec(text))) {
    var decls = {};
    m[2].split(';').forEach(function (d) { var i = d.indexOf(':'); if (i > 0) decls[jsName(d.slice(0, i))] = d.slice(i + 1).trim(); });
    m[1].split(',').forEach(function (sel) {
      sel = sel.trim().toLowerCase();
      if (!/^[a-z]+$/.test(sel)) return;
      var r = cssRules[sel] || (cssRules[sel] = {});
      for (var k in decls) r[k] = decls[k];
    });
  }
}
// Builds DOM from markup into parent; when top is true, also runs scripts and tracks head/body.
function parseHTML(html, parent, top) {
  var re = /<script\b([^>]*)>([\s\S]*?)<\/script\s*>|<style\b[^>]*>([\s\S]*?)<\/style\s*>|<noscript\b[^>]*>[\s\S]*?<\/noscript\s*>|<!--[\s\S]*?-->|<!doctype[^>]*>|<(\/?)([a-zA-Z][a-zA-Z0-9-]*)((?:\s+[^\s=\/>]+(?:\s*=\s*(?:"[^"]*"|'[^']*'|[^\s>]+))?)*)\s*(\/?)>/gi;
  var stack = [parent], m;
  function cur() { return stack[stack.length - 1]; }
  while ((m = re.exec(html))) {
    if (m[1] !== undefined || (m[0].slice(0, 7).toLowerCase() === '<script')) {
      if (!top) continue;
      var attrs = parseAttrs(m[1] || '');
      var type = (attrs.type || '').toLowerCase();
      if (type && type !== 'text/javascript' && type !== 'application/javascript' && type !== 'module') continue;
      var s = document.createElement('script');
      for (var a in attrs) s.attributes[a] = attrs[a];
      cur().appendChild(s);
      if (attrs.src !== undefined) {
        var abs = resolveURL(attrs.src), rel = localPath(abs);
        if (rel === null) { if (BOOT.debug) H.log(1, 'script not loaded: ' + abs.replace(/\?.*$/, '')); continue; }
        var code = H.readText(rel);
        if (code === null) { if (BOOT.debug) H.log(2, 'missing script ' + rel); continue; }
        currentScript = s;
        H.eval(code, abs.replace(/\?.*$/, ''));
      } else {
        currentScript = s;
        H.eval(m[2], BASE + '#inline');
      }
      currentScript = null;
      continue;
    }
    if (m[3] !== undefined) { parseCSS(m[3]); continue; }
    var tag = m[5];
    if (!tag) continue;
    tag = tag.toLowerCase();
    if (m[4] === '/') {
      for (var i = stack.length - 1; i > 0; i--) if (stack[i].localName === tag) { stack.length = i; break; }
      continue;
    }
    if (top && (tag === 'html' || tag === 'head' || tag === 'body')) {
      var el = tag === 'html' ? document._html : tag === 'head' ? document._head : document._body;
      if (!el) {
        el = document.createElement(tag);
        if (tag === 'html') { document._html = el; document.appendChild(el); }
        else { document._html.appendChild(el); if (tag === 'head') document._head = el; else document._body = el; }
      }
      var at = parseAttrs(m[6] || '');
      for (var k in at) el.setAttribute(k, at[k]);
      stack = [document, document._html, el].filter(Boolean);
      if (tag === 'html') stack = [document, el];
      continue;
    }
    if (tag === 'meta' || tag === 'link' || tag === 'title') continue;
    var e = document.createElement(tag);
    var at2 = parseAttrs(m[6] || '');
    for (var k2 in at2) e.setAttribute(k2, at2[k2]);
    cur().appendChild(e);
    if (!VOID[tag] && m[7] !== '/') stack.push(e);
  }
}
var currentScript = null;
Object.defineProperty(Document.prototype, 'currentScript', { get: function () { return currentScript; } });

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
  var p = decodeURIComponent(m[1]);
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

// ------------------------------------------------------------------ navigator, screen, misc
var online = !!BOOT.online;
G.navigator = {
  userAgent: BOOT.userAgent, appVersion: BOOT.userAgent.replace(/^Mozilla\//, ''), appName: 'Netscape', appCodeName: 'Mozilla',
  platform: BOOT.platform || 'Linux armv8l', vendor: 'Google Inc.', product: 'Gecko', productSub: '20030107',
  language: BOOT.language, languages: [BOOT.language], cookieEnabled: true, maxTouchPoints: 5, hardwareConcurrency: BOOT.cpus || 8,
  get onLine() { return online; },
  getGamepads: function () { return []; },
  vibrate: function () { return false; }
};
G.screen = { width: VW, height: VH, availWidth: VW, availHeight: VH, colorDepth: 24, pixelDepth: 24, orientation: { angle: 0, type: 'portrait-primary' } };
Object.defineProperty(G, 'innerWidth', { get: function () { return VW; } });
Object.defineProperty(G, 'innerHeight', { get: function () { return VH; } });
Object.defineProperty(G, 'outerWidth', { get: function () { return VW; } });
Object.defineProperty(G, 'outerHeight', { get: function () { return VH; } });
Object.defineProperty(G, 'devicePixelRatio', { get: function () { return DPR; } });
var scrollY = 0;
Object.defineProperty(G, 'scrollY', { get: function () { return scrollY; } });
Object.defineProperty(G, 'pageYOffset', { get: function () { return scrollY; } });
G.scrollX = G.pageXOffset = 0;
G.scrollTo = G.scroll = function (x, y) {
  if (typeof x === 'object' && x) y = x.top;
  flushLayout();
  var max = Math.max(0, docHeight - VH);
  var ny = Math.max(0, Math.min(max, +y || 0));
  if (ny !== scrollY) { scrollY = ny; repaintOverlay = true; layersDirty = true; fireLater(G, 'scroll'); }
};
G.scrollBy = function (x, y) { G.scrollTo(0, scrollY + (+y || 0)); };
G.crypto = { getRandomValues: function (a) { H.randomBytes(a); return a; } };
G.name = '';
G.history = { length: 1, back: function () {}, forward: function () {}, go: function () {}, pushState: function () {}, replaceState: function () {}, state: null };
G.localStorage = G.sessionStorage = undefined;   // the WebView has DOM storage, but the game does not use it
(function () {
  // A small in-memory Storage, so feature checks behave; nothing in the game stores data there.
  function Storage() { this._d = {}; }
  Storage.prototype.getItem = function (k) { return Object.prototype.hasOwnProperty.call(this._d, k) ? this._d[k] : null; };
  Storage.prototype.setItem = function (k, v) { this._d[k] = String(v); };
  Storage.prototype.removeItem = function (k) { delete this._d[k]; };
  Storage.prototype.clear = function () { this._d = {}; };
  Storage.prototype.key = function (i) { return Object.keys(this._d)[i] || null; };
  Object.defineProperty(Storage.prototype, 'length', { get: function () { return Object.keys(this._d).length; } });
  G.localStorage = new Storage();
  G.sessionStorage = new Storage();
})();

// ------------------------------------------------------------------ cookies
var cookies = {};
(function () {
  try { var c = JSON.parse(BOOT.cookies || '{}'); for (var k in c) cookies[k] = c[k]; } catch (e) {}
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

// ------------------------------------------------------------------ Blob, FormData, TextDecoder
function toBytes(part) {
  if (part instanceof ArrayBuffer) return new Uint8Array(part);
  if (ArrayBuffer.isView(part)) return new Uint8Array(part.buffer, part.byteOffset, part.byteLength);
  if (part instanceof Blob) return part._bytes;
  return H.utf8Encode(String(part));
}
function Blob(parts, opts) {
  var chunks = (parts || []).map(toBytes), n = 0;
  chunks.forEach(function (c) { n += c.length; });
  var out = new Uint8Array(n), o = 0;
  chunks.forEach(function (c) { out.set(c, o); o += c.length; });
  this._bytes = out;
  this.size = n;
  this.type = opts && opts.type ? String(opts.type) : '';
}
Blob.prototype.arrayBuffer = function () { var b = this._bytes; return Promise.resolve(b.buffer.slice(b.byteOffset, b.byteOffset + b.byteLength)); };
Blob.prototype.text = function () { return Promise.resolve(H.utf8Decode(this._bytes)); };
Blob.prototype.slice = function (a, b, t) { var r = new Blob([], { type: t }); r._bytes = this._bytes.slice(a, b); r.size = r._bytes.length; return r; };
G.Blob = Blob;
G.File = function (parts, name, opts) { Blob.call(this, parts, opts); this.name = name; };
function FormData() { this._l = []; }
FormData.prototype.append = function (k, v) { this._l.push([String(k), v]); };
FormData.prototype.set = function (k, v) { this.delete(k); this.append(k, v); };
FormData.prototype.delete = function (k) { this._l = this._l.filter(function (p) { return p[0] !== k; }); };
FormData.prototype.get = function (k) { for (var i = 0; i < this._l.length; i++) if (this._l[i][0] === k) return this._l[i][1]; return null; };
FormData.prototype.has = function (k) { return this.get(k) !== null; };
G.FormData = FormData;
function TextDecoder(enc) { this.encoding = 'utf-8'; }
TextDecoder.prototype.decode = function (b) {
  if (b === undefined) return '';
  var s = H.utf8Decode(b);
  return s.charCodeAt(0) === 0xFEFF ? s.slice(1) : s;
};
G.TextDecoder = TextDecoder;
function TextEncoder() { this.encoding = 'utf-8'; }
TextEncoder.prototype.encode = function (s) { return H.utf8Encode(s === undefined ? '' : String(s)); };
G.TextEncoder = TextEncoder;
G.atob = function (s) {
  s = String(s).replace(/[\s=]+/g, '');
  var tbl = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', out = '', buf = 0, bits = 0;
  for (var i = 0; i < s.length; i++) {
    var v = tbl.indexOf(s.charAt(i));
    if (v < 0) throw new Error('InvalidCharacterError');
    buf = (buf << 6) | v; bits += 6;
    if (bits >= 8) { bits -= 8; out += String.fromCharCode((buf >> bits) & 255); }
  }
  return out;
};
G.btoa = function (s) {
  s = String(s);
  var tbl = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/', out = '';
  for (var i = 0; i < s.length; i += 3) {
    var a = s.charCodeAt(i), b = s.charCodeAt(i + 1), c = s.charCodeAt(i + 2);
    if (a > 255 || b > 255 || c > 255) throw new Error('InvalidCharacterError');
    var n = (a << 16) | ((b || 0) << 8) | (c || 0);
    out += tbl.charAt(n >> 18) + tbl.charAt((n >> 12) & 63) + (i + 1 < s.length ? tbl.charAt((n >> 6) & 63) : '=') + (i + 2 < s.length ? tbl.charAt(n & 63) : '=');
  }
  return out;
};
function dataURLBytes(u) {
  var i = u.indexOf(',');
  if (i < 0) return null;
  var meta = u.slice(5, i), data = u.slice(i + 1);
  if (/;base64$/i.test(meta)) {
    var bin = G.atob(data), out = new Uint8Array(bin.length);
    for (var j = 0; j < bin.length; j++) out[j] = bin.charCodeAt(j);
    return out;
  }
  return H.utf8Encode(decodeURIComponent(data));
}

// ------------------------------------------------------------------ XMLHttpRequest
// Stored files (https://dya.jp/d11/...) come from app storage; other dya.jp URLs answer an empty
// 204 like the WebView's interceptor; db.dya.jp, sv2.splaxserver.net and play.splax.net (the
// game's IP check, polled at the end of an online match) go to the network;
// anything else fails as the page's CSP makes it fail.
var xhrs = {}, xhrSeq = 1;
var ONLINE_HOSTS = { 'db.dya.jp': 1, 'sv2.splaxserver.net': 1, 'play.splax.net': 1 };
function requestKind(abs) {
  var p = URLParts(abs);
  if (p.protocol !== 'https:' && p.protocol !== 'http:') return abs.indexOf('blob:') === 0 ? 'blob' : abs.indexOf('data:') === 0 ? 'data' : 'fail';
  if (p.hostname === 'dya.jp') return p.protocol === 'https:' ? (localPath(abs) !== null ? 'file' : 'blocked') : 'fail';
  if (ONLINE_HOSTS[p.hostname] && p.protocol === 'https:') return 'net';
  return 'fail';
}
function XMLHttpRequest() {
  this.readyState = 0;
  this.status = 0;
  this.statusText = '';
  this.responseType = '';
  this.response = null;
  this.responseURL = '';
  this.timeout = 0;
  this.withCredentials = false;
  this.upload = new EventTarget();
  this._headers = [];
  this._respHeaders = '';
  this._id = 0;
}
XMLHttpRequest.prototype = Object.create(EventTarget.prototype);
XMLHttpRequest.prototype.constructor = XMLHttpRequest;
XMLHttpRequest.UNSENT = 0; XMLHttpRequest.OPENED = 1; XMLHttpRequest.HEADERS_RECEIVED = 2; XMLHttpRequest.LOADING = 3; XMLHttpRequest.DONE = 4;
Object.defineProperty(XMLHttpRequest.prototype, 'responseText', { get: function () {
  if (this.responseType !== '' && this.responseType !== 'text') throw new Error('InvalidStateError');
  return this._text || '';
} });
Object.defineProperty(XMLHttpRequest.prototype, 'responseXML', { get: function () { return null; } });
XMLHttpRequest.prototype.open = function (method, url, async) {
  this._method = String(method).toUpperCase();
  this._url = resolveURL(url);
  this._async = async !== false;
  this._headers = [];
  this.readyState = 1;
  this.status = 0;
  this.response = null;
  this._text = '';
  this._aborted = false;
  this._fire('readystatechange');
};
XMLHttpRequest.prototype.setRequestHeader = function (k, v) { this._headers.push(String(k).replace(/[\r\n]/g, '') + ': ' + String(v).replace(/[\r\n]/g, '')); };
XMLHttpRequest.prototype.overrideMimeType = function (m) { this._mime = m; };
XMLHttpRequest.prototype.getResponseHeader = function (k) {
  k = String(k).toLowerCase();
  var lines = this._respHeaders.split('\r\n');
  for (var i = 0; i < lines.length; i++) { var j = lines[i].indexOf(':'); if (j > 0 && lines[i].slice(0, j).trim().toLowerCase() === k) return lines[i].slice(j + 1).trim(); }
  return null;
};
XMLHttpRequest.prototype.getAllResponseHeaders = function () { return this._respHeaders; };
XMLHttpRequest.prototype._fire = function (type, extra) {
  var ev = new Event(type);
  if (extra) for (var k in extra) ev[k] = extra[k];
  this.dispatchEvent(ev);
};
XMLHttpRequest.prototype.abort = function () {
  if (this._id) { delete xhrs[this._id]; this._id = 0; }
  if (this.readyState > 1 || (this.readyState === 1 && this._sent)) { this._aborted = true; this.readyState = 4; this.status = 0; this._fire('readystatechange'); this._fire('abort'); this._fire('loadend'); }
  this.readyState = 0;
};
XMLHttpRequest.prototype.send = function (body) {
  var self = this;
  if (this.readyState !== 1) throw new Error('InvalidStateError');
  this._sent = true;
  var kind = requestKind(this._url);
  this._fire('loadstart', { loaded: 0, total: 0, lengthComputable: false });
  if (kind === 'fail') { setTimeoutInternal(function () { self._fail(); }); return; }
  if (kind === 'blocked') { setTimeoutInternal(function () { self._done(204, 'Access-Control-Allow-Origin: https://dya.jp\r\nCache-Control: no-store\r\nContent-Type: text/plain', new ArrayBuffer(0)); }); return; }
  if (kind === 'blob' || kind === 'data') {
    var bytes = kind === 'blob' ? (blobStore[this._url] ? blobStore[this._url]._bytes : null) : dataURLBytes(this._url);
    setTimeoutInternal(function () {
      if (!bytes) { self._fail(); return; }
      self._done(200, 'Content-Type: ' + (kind === 'blob' ? blobStore[self._url].type : 'text/plain'), bytes.slice().buffer);
    });
    return;
  }
  var id = this._id = xhrSeq++;
  xhrs[id] = this;
  if (kind === 'file') {
    H.readFileAsync(id, localPath(this._url));
  } else {
    var data = null, headers = this._headers.slice();
    if (body !== undefined && body !== null && this._method !== 'GET' && this._method !== 'HEAD') {
      if (body instanceof FormData) {
        var boundary = '----WebKitFormBoundary' + Math.random().toString(36).slice(2, 18);
        var s = '';
        body._l.forEach(function (p) { s += '--' + boundary + '\r\nContent-Disposition: form-data; name="' + p[0] + '"\r\n\r\n' + String(p[1]) + '\r\n'; });
        s += '--' + boundary + '--\r\n';
        data = H.utf8Encode(s);
        headers.push('Content-Type: multipart/form-data; boundary=' + boundary);
      } else if (body instanceof ArrayBuffer || ArrayBuffer.isView(body)) {
        data = toBytes(body);
      } else if (body instanceof Blob) {
        data = body._bytes;
      } else if (body instanceof URLSearchParams) {
        data = H.utf8Encode(body.toString());
        if (!this._hasHeader('content-type')) headers.push('Content-Type: application/x-www-form-urlencoded;charset=UTF-8');
      } else {
        data = H.utf8Encode(String(body));
        if (!this._hasHeader('content-type')) headers.push('Content-Type: text/plain;charset=UTF-8');
      }
    }
    headers.push('Origin: https://dya.jp');
    headers.push('Referer: ' + BASE);
    if (this.withCredentials) headers.push('X-Dya-Credentials: 1');
    H.http(id, this._method, this._url, headers.join('\n'), data);
  }
  if (this.timeout > 0) {
    var to = this.timeout;
    G.setTimeout(function () { if (self._id === id && xhrs[id]) { delete xhrs[id]; self._id = 0; self.readyState = 4; self._fire('readystatechange'); self._fire('timeout'); self._fire('loadend'); } }, to);
  }
};
XMLHttpRequest.prototype._hasHeader = function (k) { return this._headers.some(function (h) { return h.toLowerCase().indexOf(k + ':') === 0; }); };
XMLHttpRequest.prototype._fail = function () {
  this.readyState = 4;
  this.status = 0;
  this._fire('readystatechange');
  this._fire('error');
  this._fire('loadend');
};
XMLHttpRequest.prototype._done = function (status, headers, body) {
  if (this._aborted) return;
  this.status = status;
  this.statusText = status === 200 ? 'OK' : status === 204 ? 'No Content' : status === 404 ? 'Not Found' : '';
  this.responseURL = this._url;
  this._respHeaders = headers || '';
  this.readyState = 2;
  this._fire('readystatechange');
  this.readyState = 3;
  this._fire('readystatechange');
  var n = body ? body.byteLength : 0;
  this._fire('progress', { loaded: n, total: n, lengthComputable: true });
  var rt = this.responseType;
  if (rt === 'arraybuffer') this.response = body || new ArrayBuffer(0);
  else if (rt === 'blob') this.response = new Blob([body || new ArrayBuffer(0)], { type: this.getResponseHeader('content-type') || '' });
  else {
    var text = body ? H.utf8Decode(body) : '';
    if (text.charCodeAt(0) === 0xFEFF) text = text.slice(1);
    this._text = text;
    if (rt === 'json') { try { this.response = JSON.parse(text); } catch (e) { this.response = null; } }
    else this.response = text;
  }
  this.readyState = 4;
  this._fire('readystatechange');
  this._fire('load', { loaded: n, total: n, lengthComputable: true });
  this._fire('loadend', { loaded: n, total: n, lengthComputable: true });
};
function onHttp(id, status, headers, body) {
  var x = xhrs[id];
  if (!x) return;
  delete xhrs[id];
  x._id = 0;
  if (status <= 0) x._fail(); else x._done(status, headers, body);
}
G.XMLHttpRequest = XMLHttpRequest;
// The game aborts its database requests with an AbortController timeout; without these the
// call throws and a logged-in match never records its result.
function AbortSignal() { EventTarget.call(this); this.aborted = false; this.reason = undefined; this.onabort = null; }
AbortSignal.prototype = Object.create(EventTarget.prototype);
AbortSignal.prototype.throwIfAborted = function () { if (this.aborted) throw this.reason; };
function AbortController() { this.signal = new AbortSignal(); }
AbortController.prototype.abort = function (reason) {
  var s = this.signal;
  if (s.aborted) return;
  s.aborted = true;
  if (reason !== undefined) s.reason = reason;
  else { s.reason = new Error('AbortError'); s.reason.name = 'AbortError'; }
  var ev = new Event('abort');
  s.dispatchEvent(ev);   // invoke() calls onabort
};
G.AbortController = AbortController;
G.AbortSignal = AbortSignal;
G.fetch = function (input, init) {
  return new Promise(function (resolve, reject) {
    var signal = init && init.signal;
    if (signal && signal.aborted) { reject(signal.reason); return; }
    var x = new XMLHttpRequest();
    x.open((init && init.method) || 'GET', typeof input === 'string' ? input : input.url, true);
    if (init && init.headers) {
      var hs = init.headers;
      if (typeof hs.forEach === 'function') hs.forEach(function (v, k) { x.setRequestHeader(k, v); });
      else if (Array.isArray(hs)) hs.forEach(function (h) { x.setRequestHeader(h[0], h[1]); });
      else for (var k in hs) x.setRequestHeader(k, hs[k]);
    }
    if (init && init.credentials === 'include') x.withCredentials = true;
    var onAbort = null;
    if (signal) { onAbort = function () { x.abort(); reject(signal.reason); }; signal.addEventListener('abort', onAbort); }
    x.responseType = 'arraybuffer';
    x.onload = function () {
      if (signal && onAbort) signal.removeEventListener('abort', onAbort);
      var buf = x.response;
      resolve({ ok: x.status >= 200 && x.status < 300, status: x.status, url: x.responseURL,
                arrayBuffer: function () { return Promise.resolve(buf); },
                text: function () { return Promise.resolve(H.utf8Decode(buf)); },
                json: function () { return Promise.resolve(JSON.parse(H.utf8Decode(buf))); },
                blob: function () { return Promise.resolve(new Blob([buf])); } });
    };
    x.onerror = function () { if (signal && onAbort) signal.removeEventListener('abort', onAbort); reject(new TypeError('Failed to fetch')); };
    x.send(init && init.body);
  });
};

// ------------------------------------------------------------------ WebSocket
var sockets = {}, wsSeq = 1;
function WebSocket(url) {
  var abs = String(url);
  this.url = abs;
  this.readyState = 0;
  this.protocol = '';
  this.extensions = '';
  this.binaryType = 'blob';
  this.bufferedAmount = 0;
  var p = URLParts(abs);
  this._id = wsSeq++;
  sockets[this._id] = this;
  if (p.protocol !== 'wss:' || p.hostname !== 'sv2.splaxserver.net') {
    var self = this;
    setTimeoutInternal(function () { self.readyState = 3; self.dispatchEvent(new Event('error')); var ev = new Event('close'); ev.code = 1006; ev.reason = ''; ev.wasClean = false; self.dispatchEvent(ev); delete sockets[self._id]; });
    return;
  }
  H.wsOpen(this._id, abs);
}
WebSocket.prototype = Object.create(EventTarget.prototype);
WebSocket.prototype.constructor = WebSocket;
WebSocket.CONNECTING = 0; WebSocket.OPEN = 1; WebSocket.CLOSING = 2; WebSocket.CLOSED = 3;
WebSocket.prototype.CONNECTING = 0; WebSocket.prototype.OPEN = 1; WebSocket.prototype.CLOSING = 2; WebSocket.prototype.CLOSED = 3;
WebSocket.prototype.send = function (d) {
  if (this.readyState === 0) throw new Error("Failed to execute 'send' on 'WebSocket': Still in CONNECTING state.");
  if (this.readyState !== 1) return;
  H.wsSend(this._id, String(d));
};
WebSocket.prototype.close = function () {
  if (this.readyState >= 2) return;
  this.readyState = 2;
  H.wsClose(this._id);
};
function onWs(id, type, data) {
  var s = sockets[id];
  if (!s) return;
  if (type === 0) { s.readyState = 1; s.dispatchEvent(new Event('open')); }
  else if (type === 1) { var ev = new Event('message'); ev.data = data; ev.origin = s.url.replace(/^(wss?:\/\/[^\/]+).*$/, '$1'); s.dispatchEvent(ev); }
  else if (type === 2) { s.dispatchEvent(new Event('error')); }
  else if (type === 3) {
    s.readyState = 3;
    delete sockets[id];
    var c = new Event('close');
    var i = data.indexOf(' ');
    c.code = parseInt(i < 0 ? data : data.slice(0, i), 10) || 1006;
    c.reason = i < 0 ? '' : data.slice(i + 1);
    c.wasClean = c.code === 1000;
    s.dispatchEvent(c);
  }
}
G.WebSocket = WebSocket;

// ------------------------------------------------------------------ Web Audio (the subset used)
var audioBuffers = {}, audioSeq = 1, audioPending = {};
function AudioParam(v) { this.value = v; this.defaultValue = v; }
AudioParam.prototype.setValueAtTime = function (v) { this.value = v; return this; };
AudioParam.prototype.linearRampToValueAtTime = function (v) { this.value = v; return this; };
AudioParam.prototype.exponentialRampToValueAtTime = function (v) { this.value = v; return this; };
AudioParam.prototype.cancelScheduledValues = function () { return this; };
function AudioNode(ctx) { this.context = ctx; this._outs = []; this.numberOfInputs = 1; this.numberOfOutputs = 1; this.channelCount = 2; }
AudioNode.prototype = Object.create(EventTarget.prototype);
AudioNode.prototype.connect = function (n) { this._outs.push(n); return n; };
AudioNode.prototype.disconnect = function () { this._outs = []; };
function GainNode(ctx) { AudioNode.call(this, ctx); this.gain = new AudioParam(1); }
GainNode.prototype = Object.create(AudioNode.prototype);
function AudioBuffer(id, frames, channels, rate, ctxRate) {
  this._id = id;
  this.sampleRate = ctxRate;
  this.length = Math.round(frames * ctxRate / rate);
  this.duration = frames / rate;
  this.numberOfChannels = channels;
}
AudioBuffer.prototype.getChannelData = function () { return new Float32Array(this.length); };
function AudioBufferSourceNode(ctx) { AudioNode.call(this, ctx); this.buffer = null; this.loop = false; this.playbackRate = new AudioParam(1); this.onended = null; this._voice = 0; }
AudioBufferSourceNode.prototype = Object.create(AudioNode.prototype);
function chainGain(node, depth) {
  // product of the gains on the first path to the destination (or 0 if it never reaches it)
  if (node instanceof AudioDestinationNode) return 1;
  if (depth > 8) return 0;
  var best = 0;
  for (var i = 0; i < node._outs.length; i++) {
    var o = node._outs[i];
    var g = chainGain(o, depth + 1);
    if (o instanceof GainNode) g *= o.gain.value;
    best += g;
  }
  return best;
}
AudioBufferSourceNode.prototype.start = function (when, offset, duration) {
  if (!this.buffer || this._started) return;
  this._started = true;
  var g = chainGain(this, 0);
  this._voice = H.audioPlay(this.buffer._id, +offset || 0, duration === undefined ? -1 : +duration, g);
  var self = this;
  var ms = ((duration === undefined ? this.buffer.duration - (+offset || 0) : +duration) * 1000) | 0;
  if (this.onended || (this.__ls && this.__ls.ended)) G.setTimeout(function () { self.dispatchEvent(new Event('ended')); }, Math.max(0, ms));
};
AudioBufferSourceNode.prototype.stop = function () { if (this._voice) H.audioStop(this._voice); };
function AudioDestinationNode(ctx) { AudioNode.call(this, ctx); this.maxChannelCount = 2; }
AudioDestinationNode.prototype = Object.create(AudioNode.prototype);
function AudioContext() {
  this.sampleRate = H.audioRate();
  this.destination = new AudioDestinationNode(this);
  this.state = 'running';
  this._t0 = H.now();
  this.listener = {};
  this.onstatechange = null;
}
AudioContext.prototype = Object.create(EventTarget.prototype);
Object.defineProperty(AudioContext.prototype, 'currentTime', { get: function () { return (H.now() - this._t0) / 1000; } });
AudioContext.prototype.resume = function () { this.state = 'running'; return Promise.resolve(); };
AudioContext.prototype.suspend = function () { return Promise.resolve(); };
AudioContext.prototype.close = function () { this.state = 'closed'; return Promise.resolve(); };
AudioContext.prototype.createGain = function () { return new GainNode(this); };
AudioContext.prototype.createBufferSource = function () { return new AudioBufferSourceNode(this); };
AudioContext.prototype.decodeAudioData = function (ab, ok, err) {
  var ctx = this;
  return new Promise(function (resolve, reject) {
    var id = audioSeq++;
    audioPending[id] = function (good) {
      var info = good ? H.audioBufferInfo(id) : null;
      if (info) {
        var buf = new AudioBuffer(id, info[0], info[1], info[2], ctx.sampleRate);
        if (ok) { try { ok(buf); } catch (e) { reportError(e); } }
        resolve(buf);
      } else {
        var e = new Error('Unable to decode audio data');
        if (err) { try { err(e); } catch (e2) { reportError(e2); } }
        reject(e);
      }
    };
    if (!(ab instanceof ArrayBuffer)) { setTimeoutInternal(function () { var f = audioPending[id]; delete audioPending[id]; f(false); }); return; }
    H.decodeAudio(id, ab);
  });
};
G.AudioContext = G.webkitAudioContext = AudioContext;
G.GainNode = GainNode; G.AudioBufferSourceNode = AudioBufferSourceNode; G.AudioBuffer = AudioBuffer;

// ------------------------------------------------------------------ layout and compositing
// The page is the canvases plus, rarely, the "da" panel (block boxes with background images and an
// image link). Canvases become compositor layers; everything else is painted into one overlay canvas.
var docHeight = VH, layersDirty = true, repaintOverlay = true;
var overlay = null, overlayCtx = null, overlayOps = [];
var lastLayers = '';
var bgImages = {};
function bgImage(url) {
  var m = /url\(\s*['"]?([^'")]+)['"]?\s*\)/.exec(url || '');
  if (!m) return null;
  var abs = resolveURL(m[1]);
  var img = bgImages[abs];
  if (!img) { img = bgImages[abs] = new HTMLImageElement(); img.addEventListener('load', function () { repaintOverlay = true; markLayout(); }); img.src = abs; }
  return img;
}
function cs(el, k) {   // inline style, then the page's simple tag rules
  var v = el.style[k];
  if (v !== '' && v !== undefined) return v;
  var r = cssRules[el.localName];
  return r && r[k] !== undefined ? r[k] : '';
}
function edge(el, k, ref) {
  var t = parsePx(cs(el, k + 'Top'), ref), r = parsePx(cs(el, k + 'Right'), ref), b = parsePx(cs(el, k + 'Bottom'), ref), l = parsePx(cs(el, k + 'Left'), ref);
  var all = cs(el, k);
  if (all) {
    var p = all.trim().split(/\s+/);
    var v = p.map(function (x) { return x === 'auto' ? 'auto' : parsePx(x, ref); });
    var T = v[0], R = v.length > 1 ? v[1] : T, B = v.length > 2 ? v[2] : T, L = v.length > 3 ? v[3] : R;
    if (t === null) t = T; if (r === null) r = R; if (b === null) b = B; if (l === null) l = L;
  }
  return { t: t === 'auto' ? 'auto' : t || 0, r: r === 'auto' ? 'auto' : r || 0, b: b === 'auto' ? 'auto' : b || 0, l: l === 'auto' ? 'auto' : l || 0 };
}
function isInline(el) {
  var d = cs(el, 'display');
  if (d) return d.indexOf('inline') === 0;
  return el.localName === 'a' || el.localName === 'img' || el.localName === 'span' || (el.localName === 'canvas' && !(cssRules.canvas && cssRules.canvas.display === 'block'));
}
// Lays out el's children in a containing block; returns the content height used by in-flow boxes.
function layoutChildren(el, cx, cy, cw, abs) {
  var y = cy, lineX = cx, lineH = 0;
  for (var i = 0; i < el.childNodes.length; i++) {
    var c = el.childNodes[i];
    if (c.nodeType !== 1) continue;
    if (c.localName === 'script' || c.localName === 'style' || c.localName === 'noscript') continue;
    if (cs(c, 'display') === 'none') { c._box = null; markHidden(c); continue; }
    var pos = cs(c, 'position');
    if (pos === 'absolute' || pos === 'fixed') {
      // static position for missing offsets
      var stX = lineH ? lineX : cx, stY = y;
      abs.push({ el: c, sx: stX, sy: stY, fixed: pos === 'fixed' });
      continue;
    }
    if (isInline(c)) {
      var wh = intrinsic(c, cw);
      c._box = { x: lineX, y: y, w: wh[0], h: wh[1] };
      c._fixed = false;
      layoutChildren(c, lineX, y, wh[0], abs);
      if (c.localName === 'a') {   // an inline box around its content
        var bb = contentBounds(c);
        if (bb) { c._box = bb; wh = [bb.w, bb.h]; }
      }
      lineX += wh[0];
      lineH = Math.max(lineH, wh[1]);
      continue;
    }
    if (lineH) { y += lineH; lineH = 0; lineX = cx; }
    y = layoutBlock(c, cx, y, cw, abs);
  }
  if (lineH) y += lineH;
  return y - cy;
}
function contentBounds(el) {
  var r = null;
  walk(el, function (n) { if (n._box) { var b = n._box; if (!r) r = { x: b.x, y: b.y, w: b.w, h: b.h }; else { var x1 = Math.max(r.x + r.w, b.x + b.w), y1 = Math.max(r.y + r.h, b.y + b.h); r.x = Math.min(r.x, b.x); r.y = Math.min(r.y, b.y); r.w = x1 - r.x; r.h = y1 - r.y; } } });
  return r;
}
function markHidden(el) { walk(el, function (n) { n._box = null; }); }
function intrinsic(c, cw) {
  var w = parsePx(cs(c, 'width'), cw), h = parsePx(cs(c, 'height'), null);
  if (c.localName === 'canvas') { if (w === null) w = c._w; if (h === null) h = c._h; }
  else if (c.localName === 'img') { if (w === null) w = c.width; if (h === null) h = c.height; }
  return [w || 0, h || 0];
}
function layoutBlock(c, cx, y, cw, abs) {
  var m = edge(c, 'margin', cw), p = edge(c, 'padding', cw);
  var w = parsePx(cs(c, 'width'), cw);
  var h = parsePx(cs(c, 'height'), null);
  if (c.localName === 'canvas') { var ih = intrinsic(c, cw); w = ih[0]; h = ih[1]; }
  var ml = m.l === 'auto' ? 0 : m.l, mr = m.r === 'auto' ? 0 : m.r;
  if (w === null) w = Math.max(0, cw - ml - mr - p.l - p.r);
  else if (m.l === 'auto' && m.r === 'auto') ml = Math.max(0, (cw - w - p.l - p.r) / 2);
  else if (m.l === 'auto') ml = Math.max(0, cw - w - p.l - p.r - mr);
  var x = cx + ml;
  var top = y + (m.t === 'auto' ? 0 : m.t);
  var inner = layoutChildren(c, x + p.l, top + p.t, w, abs);
  if (h === null) h = inner;
  c._box = { x: x, y: top, w: w + p.l + p.r, h: h + p.t + p.b };
  c._fixed = false;
  return top + c._box.h + (m.b === 'auto' ? 0 : m.b);
}
function layoutAbs(list, cbx, cby, cbw, cbh) {
  for (var i = 0; i < list.length; i++) {
    var a = list[i], c = a.el;
    var l = parsePx(cs(c, 'left'), cbw), t = parsePx(cs(c, 'top'), cbh);
    var x = l === null ? a.sx : (a.fixed ? 0 : cbx) + l, y = t === null ? a.sy : (a.fixed ? 0 : cby) + t;
    var w = parsePx(cs(c, 'width'), cbw), h = parsePx(cs(c, 'height'), cbh);
    var p = edge(c, 'padding', cbw);
    if (c.localName === 'canvas' || c.localName === 'img') { var ih = intrinsic(c, cbw); w = ih[0]; h = ih[1]; }
    var inner = [];
    var used = layoutChildren(c, x + p.l, y + p.t, w === null ? 0 : w, inner);
    if (w === null) { var cb = contentBounds(c); w = cb ? cb.x + cb.w - x : 0; }
    if (h === null) h = used;
    c._box = { x: x, y: y, w: w + p.l + p.r, h: h + p.t + p.b };
    c._fixed = a.fixed;
    layoutAbs(inner, x, y, w, h);
  }
}
var layoutRunning = false;
function flushLayout() {
  if (!docDirty || layoutRunning || !document._body) return;
  layoutRunning = true;
  docDirty = false;
  var body = document._body;
  var bodyPos = cs(body, 'position') || 'static';
  var abs = [];
  var bh = layoutChildren(body, 0, 0, VW, abs);
  body._box = { x: 0, y: 0, w: VW, h: Math.max(bh, VH) };
  if (document._html) document._html._box = body._box;
  layoutAbs(abs, 0, 0, VW, VH);
  // scrollable height: with a fixed body nothing scrolls
  var maxY = VH;
  if (bodyPos !== 'fixed') {
    walk(body, function (n) { if (n._box && !n._fixed) maxY = Math.max(maxY, n._box.y + n._box.h); });
  }
  docHeight = maxY;
  if (scrollY > Math.max(0, docHeight - VH)) scrollY = Math.max(0, docHeight - VH);
  layersDirty = true;
  repaintOverlay = true;
  layoutRunning = false;
}
function collectPaint() {
  // paint order = tree order; canvases become layers, other boxes paint into the overlay
  var layers = [], ops = [];
  function visit(n) {
    if (n.nodeType !== 1 || !n._box) return;
    if (cs(n, 'visibility') === 'hidden') return;
    var b = n._box, sy = n._fixed ? 0 : scrollY;
    if (n.localName === 'canvas') {
      if (n._kind) {
        // canvases above overlay content would need several overlays; the page never does that
        layers.push(n.__canvasId, b.x, b.y - sy, b.w, b.h);
      }
      return;
    }
    var bgc = cs(n, 'backgroundColor'), bgi = cs(n, 'backgroundImage');
    if (bgc && bgc !== 'transparent') ops.push({ t: 'fill', c: bgc, x: b.x, y: b.y - sy, w: b.w, h: b.h });
    if (bgi && bgi !== 'none') {
      var img = bgImage(bgi);
      if (img) ops.push({ t: 'bg', img: img, el: n, x: b.x, y: b.y - sy, w: b.w, h: b.h });
    }
    if (n.localName === 'img' && n._src) ops.push({ t: 'img', img: n, x: b.x, y: b.y - sy, w: b.w, h: b.h });
    for (var i = 0; i < n.childNodes.length; i++) visit(n.childNodes[i]);
  }
  if (document._body) visit(document._body);
  return { layers: layers, ops: ops };
}
function paintOverlay(ops) {
  if (!ops.length) return false;
  if (!overlay) {
    overlay = new HTMLCanvasElement();
    overlay.width = Math.round(VW * DPR);
    overlay.height = Math.round(VH * DPR);
    overlayCtx = overlay.getContext('2d');
  }
  var c = overlayCtx;
  c.setTransform(1, 0, 0, 1, 0, 0);
  c.clearRect(0, 0, overlay.width, overlay.height);
  c.setTransform(DPR, 0, 0, DPR, 0, 0);
  ops.forEach(function (o) {
    if (o.y > VH || o.y + o.h < 0) return;
    if (o.t === 'fill') { c.fillStyle = o.c; c.fillRect(o.x, o.y, o.w, o.h); }
    else if (o.t === 'img') { if (o.img._complete && o.img._nw) c.drawImage(o.img, o.x, o.y, o.w, o.h); }
    else if (o.t === 'bg') {
      var img = o.img;
      if (!img._complete || !img._nw) return;
      var size = cs(o.el, 'backgroundSize'), posv = (cs(o.el, 'backgroundPosition') || '0% 0%').split(/\s+/);
      var iw = img._nw, ih = img._nh;
      if (/^100%\s+auto$/.test(size)) { ih = ih * o.w / iw; iw = o.w; }
      var px = posv[0] === 'center' ? 0.5 : posv[0] === 'right' ? 1 : 0;
      var py = (posv[1] || 'center') === 'center' ? 0.5 : posv[1] === 'bottom' ? 1 : 0;
      var dx = o.x + (o.w - iw) * px, dy = o.y + (o.h - ih) * py;
      c.save();
      c.beginPath(); c.rect(o.x, o.y, o.w, o.h);
      // clip by drawing only the visible part of the image
      var sx0 = Math.max(o.x, dx), sy0 = Math.max(o.y, dy), sx1 = Math.min(o.x + o.w, dx + iw), sy1 = Math.min(o.y + o.h, dy + ih);
      if (sx1 > sx0 && sy1 > sy0) {
        var kx = img._nw / iw, ky = img._nh / ih;
        c.drawImage(img, (sx0 - dx) * kx, (sy0 - dy) * ky, (sx1 - sx0) * kx, (sy1 - sy0) * ky, sx0, sy0, sx1 - sx0, sy1 - sy0);
      }
      c.restore();
    }
  });
  return true;
}
// Called at the end of every task: layout, overlay, layer list for the compositor.
function flush() {
  flushLayout();
  if (!layersDirty && !repaintOverlay) return;
  var p = collectPaint();
  var hasOverlay = false;
  if (repaintOverlay || layersDirty) hasOverlay = paintOverlay(p.ops);
  var layers = p.layers;
  if (hasOverlay) layers = layers.concat([overlay.__canvasId, 0, 0, VW, VH]);
  var key = layers.join(',');
  if (key !== lastLayers) { lastLayers = key; H.setLayers(layers); }
  layersDirty = false;
  repaintOverlay = false;
}
function hitTest(x, y) {
  flushLayout();
  var hit = null;
  function visit(n) {
    if (n.nodeType !== 1 || !n._box) return;
    var b = n._box, sy = n._fixed ? 0 : scrollY;
    if (x >= b.x && x < b.x + b.w && y >= b.y - sy && y < b.y - sy + b.h) hit = n;
    for (var i = 0; i < n.childNodes.length; i++) visit(n.childNodes[i]);
  }
  if (document._body) visit(document._body);
  return hit || document._body;
}

// ------------------------------------------------------------------ touch input
function Touch(id, x, y, target) {
  this.identifier = id;
  this.clientX = x; this.clientY = y;
  this.pageX = x; this.pageY = y + scrollY;
  this.screenX = x; this.screenY = y;
  this.radiusX = this.radiusY = 1; this.rotationAngle = 0; this.force = 1;
  this.target = target;
}
function TouchList(arr) { for (var i = 0; i < arr.length; i++) this[i] = arr[i]; this.length = arr.length; }
TouchList.prototype.item = function (i) { return this[i] || null; };
G.Touch = Touch; G.TouchList = TouchList;
function TouchEvent(type) { Event.call(this, type, { bubbles: true, cancelable: true }); }
TouchEvent.prototype = Object.create(Event.prototype);
G.TouchEvent = TouchEvent;
var touchTargets = {};   // pointer id -> element it started on
var tapStart = {};
var TYPES = ['touchstart', 'touchmove', 'touchend', 'touchcancel'];
function onTouch(type, arr, changed) {
  var all = [], changedT = [];
  for (var i = 0; i < arr.length; i += 3) {
    var id = arr[i], x = arr[i + 1], y = arr[i + 2];
    if (type === 0 && id === changed) touchTargets[id] = hitTest(x, y);
    var t = new Touch(id, x, y, touchTargets[id] || document._body);
    if (id === changed || type === 1) changedT.push(t);
    if (!((type === 2 || type === 3) && id === changed)) all.push(t);
  }
  if (type === 1 && !changedT.length) return;
  var first = changedT[0];
  var target = first ? first.target : document._body;
  var ev = new TouchEvent(TYPES[type]);
  ev.touches = new TouchList(all);
  ev.targetTouches = new TouchList(all.filter(function (t) { return t.target === target; }));
  ev.changedTouches = new TouchList(changedT);
  ev.altKey = ev.ctrlKey = ev.metaKey = ev.shiftKey = false;
  ev.isTrusted = true;
  ev.view = G;
  ev.detail = 0;
  ev.which = 0;
  var notPrevented = target.dispatchEvent(ev);
  // A tap that the page did not cancel becomes a click (links of the "da" panel)
  if (type === 0) tapStart[changed] = { x: first.clientX, y: first.clientY, ok: notPrevented };
  else if (type === 2 && first) {
    var s = tapStart[changed];
    delete tapStart[changed];
    if (s && notPrevented && s.ok && Math.abs(s.x - first.clientX) < 10 && Math.abs(s.y - first.clientY) < 10) click(first.clientX, first.clientY);
    delete touchTargets[changed];
  } else if (type === 1 && first) {
    var s2 = tapStart[changed];
    if (s2 && (Math.abs(s2.x - first.clientX) >= 10 || Math.abs(s2.y - first.clientY) >= 10)) s2.ok = false;
  } else if (type === 3) { delete tapStart[changed]; delete touchTargets[changed]; }
}
function click(x, y) {
  var t = hitTest(x, y);
  var ev = new Event('click', { bubbles: true, cancelable: true });
  ev.clientX = ev.pageX = x; ev.clientY = y; ev.pageY = y + scrollY; ev.button = 0; ev.isTrusted = true;
  if (!t.dispatchEvent(ev)) return;
  for (var n = t; n && n !== document; n = n.parentNode) {
    if (n.localName === 'a' && n.attributes.href !== undefined) { navigate(n.attributes.href); return; }
  }
}

// ------------------------------------------------------------------ lifecycle and entry points
function fire(target, type) { target.dispatchEvent(new Event(type)); }
function start() {
  var html = H.readText('m.html');
  if (html === null) { H.log(2, 'm.html missing'); return; }
  parseHTML(html, document, true);
  if (!document._body) { document._body = document.createElement('body'); (document._html || document).appendChild(document._body); }
  document.readyState = 'interactive';
  fire(document, 'readystatechange');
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
  touch: function (type, arr, changed) { try { onTouch(type, arr, changed); } catch (e) { reportError(e); } flush(); },
  onHttp: function (id, status, headers, body) { try { onHttp(id, status, headers, body); } catch (e) { reportError(e); } flush(); },
  onImage: function (id, ok, w, h) { try { onImage(id, ok, w, h); } catch (e) { reportError(e); } flush(); },
  onWs: function (id, type, data) { try { onWs(id, type, data); } catch (e) { reportError(e); } flush(); },
  event: function (name, payload) {
    try {
      if (name === 'online' || name === 'offline') { var was = online; online = name === 'online'; if (was !== online) fire(G, name); }
      else if (name === 'audio') { var p = payload.split(','); var f = audioPending[+p[0]]; delete audioPending[+p[0]]; if (f) f(p[1] === '1'); }
      else if (name === 'visibility') { hidden = payload === 'hidden'; fire(document, 'visibilitychange'); }
      else if (name === 'unload') { if (typeof G.onbeforeunload === 'function') G.onbeforeunload(new Event('beforeunload')); fire(G, 'unload'); }
      else if (name === 'resize') { var s = payload.split(','); VW = +s[0]; VH = +s[1]; markLayout(); fire(G, 'resize'); }
    } catch (e) { reportError(e); }
    flush();
  },
  onError: function (msg) { errors.push(msg); if (errors.length > 50) errors.shift(); },
  errors: errors,
  flush: flush
};
})();
