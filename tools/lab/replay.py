#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""replay.py APK|-: frames repeated by gl_replay.cc and frames three.js draws itself, in turns, give the same picture.
Two small scenes are drawn with the page's renderer on the title, each twice: only by three.js, and with fast
rendering on. Objects appear and vanish, move and stand still, materials change their texture (then three.js draws
that frame), so that each way of drawing follows the other with every state left behind. Exit code 1: a difference."""
import sys, json
import lab

TEST = r"""(function () {
  var st = __threeFast, gl = renderer.getContext(), T = THREE, W = gl.drawingBufferWidth, H = gl.drawingBufferHeight;
  var px = new Uint8Array(W * H * 4);
  function hash() {
    gl.readPixels(0, 0, W, H, 6408, 5121, px);
    var u = new Uint32Array(px.buffer), h = 0x811c9dc5 | 0;
    for (var i = 0; i < u.length; i++) h = Math.imul(h ^ u[i], 16777619);
    return h >>> 0;
  }
  function rnd(s) { return function () { s = (s + 0x6D2B79F5) >>> 0; var t = Math.imul(s ^ (s >>> 15), s | 1); t ^= t + Math.imul(t ^ (t >>> 7), t | 61); return ((t ^ (t >>> 14)) >>> 0) / 4294967296; }; }
  function tex(c) {
    var d = new Uint8Array(4 * 4 * 4);
    for (var i = 0; i < 16; i++) d.set(i % 3 ? c : [255, 255, 255, 255], i * 4);
    var t = new T.DataTexture(d, 4, 4, T.RGBAFormat); t.needsUpdate = true; return t;
  }
  var A = tex([200, 60, 20, 255]), B = tex([20, 90, 220, 255]);
  function mesh(s, size, material, x, y, z) {
    var m = new T.Mesh(new T.BoxBufferGeometry(size, size, size), material);
    m.position.set(x, y, z); s.add(m); return m;
  }
  // everything between -3.5 and 3.5 is seen, however narrow the screen
  function camera() {
    var c = new T.PerspectiveCamera(50, W / H, .1, 100); c.position.set(0, 1, 9 * Math.max(1, H / W)); return c;
  }
  function base() {
    var s = new T.Scene(); s.background = new T.Color(0x203040); s.add(new T.AmbientLight(0xffffff, 1)); return s;
  }
  // a big object and a small one with the same program; the big one keeps still
  function ball() {
    var s = base(), c = camera();
    var stadium = mesh(s, 3, new T.MeshBasicMaterial({ map: A }), -1.5, 0, 0);
    var b = mesh(s, 1, new T.MeshBasicMaterial({ map: A }), 2, 0, 1);
    return function (n) {
      b.visible = n % 6 > 1;
      if (b.visible && n % 6 < 4) b.position.x = 2 + (n % 5) * .2;
      if (n % 6 === 5 || n % 6 === 0) stadium.material.map = n % 12 < 6 ? B : A;
      renderer.render(s, c);
    };
  }
  // two see-through materials of one program, everything at random
  function shadows(seed) {
    var r = rnd(seed), s = base(), c = camera();
    var mats = [0, 1].map(function (i) { return new T.MeshBasicMaterial({ map: i ? A : B, transparent: true, opacity: i ? .3 : .7, color: i ? 0x40ff80 : 0xffffff }); });
    var list = [0, 1, 2, 3].map(function (i) { return mesh(s, 1.5, mats[i % 2], i * 1.6 - 2.4, 0, -i); });
    return function () {
      list.forEach(function (m) { if (r() < .25) m.visible = !m.visible; if (r() < .2) m.position.y = r() * 2 - 1; });
      if (r() < .15) c.position.x = r() - .5;
      if (r() < .12) mats[r() < .5 ? 0 : 1].map = r() < .5 ? A : B;
      if (r() < .06) mats[r() < .5 ? 0 : 1].opacity = .2 + r() * .7;
      renderer.render(s, c);
    };
  }
  function run(make, n, on) {
    var was = st.on, step = make(), out = [];
    st.on = on;
    try { for (var i = 0; i < n; i++) { step(i); out.push(hash()); } } finally { st.on = was; }
    return out;
  }
  function compare(name, make, n) {
    var fast = st.fast, slow = st.slow;
    var b = run(make, n, true), a = run(make, n, false), bad = [];
    for (var i = 0; i < n; i++) if (a[i] !== b[i]) bad.push(i);
    var seen = new Set(a).size;
    return { name: name, frames: n, repeated: st.fast - fast, three: st.slow - slow, pictures: seen, differ: bad };
  }
  var out = [compare('stadium and ball', ball, 60)];
  for (var k = 1; k <= 12; k++) out.push(compare('shadows ' + k, function () { return shadows(k); }, 81));
  return JSON.stringify(out);
})()"""

lab.start(sys.argv[1])
bad = 0
for r in json.loads(lab.js(TEST)):
    # a scene that never changes between the two ways of drawing, or shows nothing, proves nothing
    ok = not r['differ'] and r['repeated'] > 5 and r['three'] > 5 and r['pictures'] > 5
    bad += not ok
    print('ok  ' if ok else 'FAIL', r)
sys.exit(1 if bad else 0)
