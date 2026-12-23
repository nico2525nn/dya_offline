// SPDX-License-Identifier: GPL-3.0-or-later
(function () {
  if (globalThis.__lab) return 'already';
  var G = globalThis, H = __host, R = __rt;
  var L = G.__lab = { n: 0, left: 0, vt: 0, taps: [], hashAt: 0, hashes: [], log: [], cpu: [] };
  var o = { frame: R.frame, timers: R.timers, touch: R.touch, now: H.now, wall: H.wallNow, random: Math.random, D: Date };
  L.o = o;
  L.vt = Math.floor(o.now());                      // monotonic ms
  var wall0 = 1797500000000;                       // a fixed date
  var base = L.vt;
  H.now = function () { return L.vt; };
  H.wallNow = function () { return wall0 + (L.vt - base); };
  var RD = o.D;
  function FD(y, m, d, h, mi, s, ms) {
    if (!(this instanceof FD)) return new RD(H.wallNow()).toString();
    var n = arguments.length;
    var r = n === 0 ? new RD(H.wallNow()) : n === 1 ? new RD(y) : new RD(y, m, d === undefined ? 1 : d, h || 0, mi || 0, s || 0, ms || 0);
    Object.setPrototypeOf(r, FD.prototype); return r;
  }
  FD.prototype = Object.create(RD.prototype); FD.prototype.constructor = FD;
  FD.now = function () { return H.wallNow(); }; FD.parse = RD.parse; FD.UTC = RD.UTC;
  G.Date = FD;
  var seed = 12345;
  L.seed = function (s) { seed = s >>> 0; };
  Math.random = function () { seed = (seed + 0x6D2B79F5) >>> 0; var t = seed; t = Math.imul(t ^ (t >>> 15), t | 1); t ^= t + Math.imul(t ^ (t >>> 7), t | 61); return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
  var cs = document.getElementsByTagName('canvas');
  for (var i = 0; i < cs.length; i++) { var g = cs[i].getContext('webgl'); if (g) { L.gl = g; L.glc = cs[i]; } else L.c2 = cs[i].getContext('2d'), L.c2c = cs[i]; }
  // the game's own pacing counters, as on a device that keeps up
  low_speed_ct = 0; low_speed_ct2 = 0; adj_ct = 0; adj_utm2_stk = 0; adj_utm = adj_utm2 = +new Date();
  function fnv(u32) { var h = 0x811c9dc5 | 0; for (var i = 0; i < u32.length; i++) h = Math.imul(h ^ u32[i], 16777619); return (h >>> 0).toString(16); }
  var px = null;
  var mbuf = new Float64Array(1 << 16);
  L.mhash = function () {
    var k = 0, h = 0x811c9dc5 | 0;
    function add(e) { for (var i = 0; i < e.length; i++) { mbuf[k++] = e[i]; if (k === mbuf.length) flushB(); } }
    function flushB() { var u = new Uint32Array(mbuf.buffer, 0, k * 2); for (var i = 0; i < u.length; i++) h = Math.imul(h ^ u[i], 16777619); k = 0; }
    scene.traverse(function (o) { add(o.matrix.elements); add(o.matrixWorld.elements); if (o.isSkinnedMesh) { add(o.bindMatrixInverse.elements); o.skeleton.update(); add(o.skeleton.boneMatrices); } });
    add(camera.matrixWorld.elements); add(camera.matrixWorldInverse.elements); add(camera.projectionMatrix.elements);
    flushB(); return (h >>> 0).toString(16);
  };
  L.hash = function () {
    var w = L.glc.width, h = L.glc.height;
    if (!px || px.length !== w * h * 4) px = new Uint8Array(w * h * 4);
    L.gl.bindFramebuffer(L.gl.FRAMEBUFFER, null);
    L.gl.readPixels(0, 0, w, h, 6408, 5121, px);
    var d = L.c2.getImageData(0, 0, L.c2c.width, L.c2c.height).data;
    return fnv(new Uint32Array(px.buffer)) + ':' + fnv(new Uint32Array(d.buffer)) + ':' + L.mhash();
  };
  R.timers = function () { return -1; };
  R.touch = function () {};
  var STEP = [17, 17, 16];
  R.frame = function (ts) {
    if (L.left <= 0) return false;
    L.left--; L.n++;
    L.vt += STEP[L.n % 3];
    o.timers();
    while (L.taps.length && L.taps[0][0] <= L.n) { var t = L.taps.shift(); o.touch(t[1], [0, t[2] / devicePixelRatio, t[3] / devicePixelRatio], t[1] === 1 ? -1 : 0); }
    o.frame(L.vt);
    if (L.each) L.each();
    if (L.hashAt && L.n % L.hashAt === 0) L.hashes.push(L.n + '=' + L.hash());
    return L.left > 0;
  };
  L.run = function (n) { L.left = n; H.requestFrame(); return L.n; };
  L.tap = function (f, x, y) { L.taps.push([f, 0, x, y], [f + 4, 2, x, y]); };
  L.drag = function (f, x0, y0, x1, y1, n) { L.taps.push([f, 0, x0, y0]); for (var i = 1; i <= n; i++) L.taps.push([f + i, 1, x0 + (x1 - x0) * i / n, y0 + (y1 - y0) * i / n]); L.taps.push([f + n + 1, 2, x1, y1]); };
  // counts of binding calls
  L.count = function () {
    var c = L.calls = {}, p = L.gl, names = Object.getOwnPropertyNames(WebGLRenderingContext.prototype);
    L.cn0 = L.n;
    names.forEach(function (k) {
      var d = Object.getOwnPropertyDescriptor(WebGLRenderingContext.prototype, k);
      if (!d || typeof d.value !== 'function' || k === 'constructor') return;
      var f = d.value;
      Object.defineProperty(p, k, { configurable: true, writable: true, value: function () { c['gl.' + k] = (c['gl.' + k] || 0) + 1; return f.apply(this, arguments); } });
    });
    var q = CanvasRenderingContext2D.prototype;
    Object.getOwnPropertyNames(q).forEach(function (k) {
      var d = Object.getOwnPropertyDescriptor(q, k);
      if (!d || k === 'constructor') return;
      if (typeof d.value === 'function') { var f = d.value; q[k] = function () { c['2d.' + k] = (c['2d.' + k] || 0) + 1; return f.apply(this, arguments); }; }
      else if (d.set) { var st = d.set, gt = d.get; Object.defineProperty(q, k, { configurable: true, get: function () { c['2d.get ' + k] = (c['2d.get ' + k] || 0) + 1; return gt.call(this); }, set: function (v) { c['2d.' + k + '='] = (c['2d.' + k + '='] || 0) + 1; st.call(this, v); } }); }
    });
  };
  return 'installed at ' + L.vt + ' pixl_rt ' + pixl_rt;
})()
