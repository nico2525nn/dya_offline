// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: only what changed
// Every frame three.js r109 recomputes the matrices of all 460 objects, tests and sorts them and sets up each
// of some 25 draws from nothing (360 WebGL calls), although between two frames only a few objects move.
// Here renderer.render does the same work on the same data with memory:
//  - an object's matrices are computed again only when its position, rotation or scale, or its parent moved
//    (with three.js's own functions, so to the same bits);
//  - the draws of a frame three.js rendered are kept (native: gl_replay.cc) with a note of everything they
//    were made from; as long as it is the same, the frame is those draws with the new matrices, in the order
//    three.js would sort them.
// Anything else (a new object, another texture, a changed material, a kind of object not known here) is
// rendered by three.js itself, and its draws are kept for the next frames. The first time, the order found
// here is checked against three.js's; if they differ, three.js does everything from then on.
// The parts: 74-three-objects.js (matrices, with -players.js), -view.js (the camera), -list.js (what is drawn), -notes.js (what
// kept draws were made from), -bones.js, and -ahead.js for what is done before the first match.
function threeHook(o, name, before) {
  var f = o[name];
  if (typeof f === 'function') o[name] = function () { before(this); return f.apply(this, arguments); };
}
function installThree(THREE) {
  if (!THREE || THREE.REVISION !== '109' || !H.glReplay) return;
  var Renderer = THREE.WebGLRenderer;
  THREE.WebGLRenderer = function (parameters) { var r = new Renderer(parameters); fastRenderer(THREE, r); return r; };
  THREE.WebGLRenderer.prototype = Renderer.prototype;
}

function fastRenderer(THREE, renderer) {
  var stock = renderer.render, gl = renderer.getContext();
  var DRAW = 57;                               // floats, see kDynamic in gl_replay.cc
  var stats = { fast: 0, slow: 0, why: {}, on: true };
  if (BOOT.debug) G.__threeFast = stats;
  var view = new ThreeView(THREE), objects = threeObjects(THREE, view), list = threeList(THREE, objects, view);
  var notes = threeNotes(THREE, renderer, objects), bones = threeBones(renderer.properties, objects);
  threeAhead(THREE, renderer, stock, objects);

  function plain(scene, camera) {
    return camera && camera.isPerspectiveCamera && camera.parent === null && camera.children.length === 0 && scene.isScene && scene.parent === null &&
      scene.autoUpdate === true && scene.overrideMaterial === null && scene.background !== null && scene.background.isColor === true &&
      scene.onAfterRender === THREE.Object3D.prototype.onAfterRender && renderer.getRenderTarget() === null && renderer.clippingPlanes.length === 0 &&
      renderer.localClippingEnabled === false && renderer.sortObjects === true && renderer.autoClear === true &&
      renderer.shadowMap.enabled === false && !(renderer.vr && renderer.vr.enabled) && !(renderer.xr && renderer.xr.enabled);
  }

  // ---- a frame
  var cap = 0, ids = null, floats = null, slots = [], clearId = -1, frameNote = null, lightNote = null;
  function room(n) {
    if (n <= cap) return;
    cap = Math.max(64, n * 2); ids = new Int32Array(cap); floats = new Float32Array(cap * DRAW); slots.length = 0;
    H.glReplayArgs(ids, view.floats, floats);
  }
  function put(r, i, camera) {
    if (slots[i] === r && r.slot === i && r.floatsAt === r.stamp && r.floatsCam === view.stamp) return;
    slots[i] = r; r.slot = i; r.floatsAt = r.stamp; r.floatsCam = view.stamp;
    var o = r.o, k = i * DRAW, f = floats, j, e;
    o.modelViewMatrix.multiplyMatrices(camera.matrixWorldInverse, r.w);
    o.normalMatrix.getNormalMatrix(o.modelViewMatrix);
    e = o.modelViewMatrix.elements; for (j = 0; j < 16; j++) f[k + j] = e[j];
    e = o.normalMatrix.elements; for (j = 0; j < 9; j++) f[k + 16 + j] = e[j];
    e = r.w.elements; for (j = 0; j < 16; j++) f[k + 25 + j] = e[j];
    if (r.skin) { e = o.bindMatrixInverse.elements; for (j = 0; j < 16; j++) f[k + 41 + j] = e[j]; }
  }
  function fast(scene, camera) {             // null when done, else why not
    var why = list.collect(camera), opaque = list.opaque, transparent = list.transparent, uploads = bones.uploads;
    if (why) return why;
    if (clearId < 0 || !sameList(notes.frame(scene), frameNote)) return 'frame';
    if (!sameList(list.lights, lightNote)) return 'lights';
    var i, a = opaque.length, n = a + transparent.length;
    for (i = 0; i < n; i++) if (!notes.good(i < a ? opaque[i] : transparent[i - a])) return 'draw';
    scene.onBeforeRender(renderer, scene, camera, null);   // counts frames for Skeleton.update
    if (!bones.update(list.skeletons)) { bones.undo(); return 'bones'; }
    room(n + 1);
    ids[0] = clearId; slots[0] = null;
    for (i = 0; i < n; i++) {
      var r = i < a ? opaque[i] : transparent[i - a];
      ids[i + 1] = r.kept.id;
      put(r, i + 1, camera);
    }
    var ok = uploads.length === 0 ? H.glReplay(gl, n + 1) : H.glReplay.apply(H, [gl, n + 1].concat(uploads));
    if (ok) return null;
    bones.undo();
    return 'gone';
  }
  var broken = false, misses = 0;
  function slow(scene, camera, why) {
    objects.settle();
    // draws that never can be kept: do not write them down every time
    if (++misses > 60 && misses % 30) { withoutMatrices(scene, camera); return; }
    var got, i;
    H.glCapture(true);
    try { withoutMatrices(scene, camera); } finally { got = H.glCapture(false); }
    var lists = renderer.renderLists.get(scene, camera), items = lists.opaque.concat(lists.transparent);
    var whole = got.length === items.length + 1 && got.indexOf(-1) < 0 && H.glIsClear(got[0]);
    if (whole && !list.collect(camera)) {
      var mine = list.opaque.concat(list.transparent);
      // a material's first frame is sorted before its program is chosen: nothing to compare with
      var settled = items.every(function (r) { return r.program.id !== -1; });
      if (mine.length !== items.length || settled && !mine.every(function (r, k) { return r.o === items[k].object; })) {
        broken = true;
        H.log(1, 'three.js draws in another order than expected: it renders by itself');
        whole = false;
      }
    } else whole = false;
    if (!whole) { for (i = 0; i < got.length; i++) if (got[i] >= 0) H.glForget(got[i]); return; }
    if (clearId >= 0) H.glForget(clearId);
    clearId = got[0];
    frameNote = notes.frame(scene); lightNote = list.lights.slice();
    for (i = 0; i < items.length; i++) {
      var r = objects.recOf.get(items[i].object);
      if (r.kept) H.glForget(r.kept.id);
      r.kept = notes.keep(got[i + 1], r);
    }
  }
  function withoutMatrices(scene, camera) {   // they are up to date
    scene.autoUpdate = false;
    try { stock.call(renderer, scene, camera); } finally { scene.autoUpdate = true; }
  }
  renderer.render = function (scene, camera) {
    if (broken || !stats.on || arguments.length > 2 || !plain(scene, camera)) { objects.forget(); return stock.apply(renderer, arguments); }
    objects.now++;
    objects.rendering = true;
    var why;
    try {
      view.update(camera, objects.now);
      objects.update(scene);
      why = fast(scene, camera);
    } catch (e) {
      broken = true; objects.rendering = laterPlayers = false;
      objects.settle();
      H.log(2, 'fast rendering failed, three.js renders by itself: ' + (e && e.stack || e));
      return stock.call(renderer, scene, camera);
    }
    try {
      if (why === null) { stats.fast++; misses = 0; return; }
      stats.slow++; stats.why[why] = (stats.why[why] || 0) + 1;
      slow(scene, camera, why);
    } finally { objects.rendering = false; }
  };
}
