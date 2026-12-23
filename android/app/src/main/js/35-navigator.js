// SPDX-License-Identifier: GPL-3.0-or-later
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
function viewWidth() { needViewport(); return VW; }
function viewHeight() { needViewport(); return VH; }
G.screen = {   // the first viewport: a resize does not change the screen
  get width() { needViewport(); return screenW; }, get height() { needViewport(); return screenH; },
  get availWidth() { return this.width; }, get availHeight() { return this.height; },
  colorDepth: 24, pixelDepth: 24, orientation: { angle: 0, type: 'portrait-primary' }
};
Object.defineProperty(G, 'innerWidth', { get: viewWidth });
Object.defineProperty(G, 'innerHeight', { get: viewHeight });
Object.defineProperty(G, 'outerWidth', { get: viewWidth });
Object.defineProperty(G, 'outerHeight', { get: viewHeight });
Object.defineProperty(G, 'devicePixelRatio', { get: function () { return DPR; } });
var scrollY = 0;
Object.defineProperty(G, 'scrollY', { get: function () { return scrollY; } });
Object.defineProperty(G, 'pageYOffset', { get: function () { return scrollY; } });
G.scrollX = G.pageXOffset = 0;
G.scrollTo = G.scroll = function (x, y) {
  if (typeof x === 'object' && x) y = x.top;
  needViewport();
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
