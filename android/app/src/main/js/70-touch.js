// SPDX-License-Identifier: GPL-3.0-or-later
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
function onTouch(type, arr, changed, time) {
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
  if (time !== undefined) ev.timeStamp = time;   // when the finger was there, not when the page hears of it
  ev.view = G;
  ev.detail = 0;
  ev.which = 0;
  if (type === 0 && all.length === 1) fingerDown = time;
  fingerTouch = type < 2 ? all[0] : null;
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
