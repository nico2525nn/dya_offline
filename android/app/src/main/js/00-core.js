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
// The viewport in CSS px. Scripts are loaded before the view has been laid out: whoever needs the size
// calls needViewport first, which waits for it.
var VW, VH, screenW, screenH;
function needViewport() {
  if (VW !== undefined) return;
  var s = H.viewport().split(',');
  screenH = docHeight = VH = +s[1];
  screenW = VW = +s[0];
}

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
