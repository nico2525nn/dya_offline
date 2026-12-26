// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: done ahead, while the title is up
// Both do one thing at a time and say whether there is more (10-timers.js calls them in turn).
var uploadAhead = null, rehearse = null;
function threeAhead(THREE, renderer, stock, objects) {
  var props = renderer.properties;
  // The two pictures all models share are 2048 x 2048: to give one to GL takes 20 ms on a fast phone. The first match
  // needs one in its first frame and the other when the first ball is hit, so they are given while the title is up, by
  // three.js itself: it uploads the texture that something, here nothing, is to be copied to.
  // (Not a THREE.DataTexture: its uuid would take from Math.random, and tools/lab compares matches number by number.)
  var nothing = { isDataTexture: true, image: { data: new Uint8Array(0), width: 0, height: 0 } };
  uploadAhead = function () {                // one at a time; true: there are more
    var scene = G.scene, next = null, more = false;
    if (!scene || !scene.isScene) return false;
    scene.traverse(function (o) {
      var t = o.isMesh && o.material && o.material.map, i = t && t.image;
      if (!i || t.version === 0 || !(i instanceof HTMLImageElement) || !i.complete || i.width < 1024 || props.get(t).__version === t.version) return;
      if (next === null) next = t; else more = more || next !== t;
    });
    if (next !== null) renderer.copyTextureToTexture({ x: 0, y: 0 }, nothing, next);
    return more;
  };
  // The first frame of a match has most of three.js to do for the first time: programs, the models' vertices, and all of
  // that in code V8 has not compiled yet. So while the title is up, one object of each kind is drawn, without a pixel of
  // it being written. A player's material gets its picture when the match begins, so it is drawn with one, too.
  // Nothing of the page's is touched but its geometries' buffers: what three.js makes for an object the first time (bones'
  // textures, a BufferGeometry of a Geometry) takes uuids from Math.random, and tools/lab compares matches number by number.
  var kinds = null, stage = null, stageCamera = null, bones = null;
  function findKinds(scene) {
    var seen = {}, picture = null, list = [];
    scene.traverse(function (o) { if (picture === null && o.isMesh && o.material && o.material.map && o.material.map.version > 0) picture = o.material.map; });
    scene.traverse(function (o) {
      var m = o.material;
      if (!o.isMesh || !m || Array.isArray(m) || !threeKnows(m)) return;
      [m.map, m.map || picture].forEach(function (map) {
        var key = [m.type, !!o.isSkinnedMesh, !!map, m.transparent, m.side, m.alphaTest, m.vertexColors, m.flatShading, m.skinning, m.fog, map && map.encoding, o.receiveShadow].join();
        if (!seen[key]) { seen[key] = true; list.push({ o: o, map: map }); }
      });
    });
    return list;
  }
  // three.js draws in the order its programs were made in, which shows where things lie in one plane. So these get their
  // numbers when the page's first material takes them, as if they were made then (again, if all had let go of them).
  var rehearsing = false;
  function numbered(p) {
    var uses = p.usedTimes, ours = 0;
    if (Object.getOwnPropertyDescriptor(p, 'usedTimes').get) return;
    ours = uses;
    Object.defineProperty(p, 'usedTimes', { configurable: true, enumerable: true, get: function () { return uses; }, set: function (n) {
      if (rehearsing) ours += n - uses;
      else if (n > uses && uses === ours) p.id = renderer.info.programs.reduce(function (most, q) { return Math.max(most, q.id); }, 0) + 1e-3;
      uses = n;
    } });
  }
  rehearse = function () {                   // one object at a time; true: there are more
    var scene = G.scene, camera = G.camera, random = Math.random, clear = renderer.autoClear;
    if (!scene || !scene.isScene || !camera || !camera.isPerspectiveCamera || objects.now > 0) return false;
    if (kinds === null) kinds = findKinds(scene);
    var kind = kinds.shift();
    if (!kind) return false;
    Math.random = function () { return 0.5; };   // for uuids: the page's own numbers stay as they are
    try {
      if (stage === null) {
        stage = new THREE.Scene(); stage.fog = scene.fog;
        stage.onBeforeRender = function () {};   // Skeleton.update counts frames there
        scene.traverse(function (o) { if (o.isLight) stage.add(o.clone()); });
        stageCamera = new THREE.PerspectiveCamera(); stageCamera.copy(camera, false);
      }
      var o = kind.o, g = o.geometry, m = o.material.clone();
      var twin = new o.constructor(g.isBufferGeometry ? g : new THREE.BufferGeometry().fromGeometry(g), m);
      if (o.isSkinnedMesh) twin.bind(bones || (bones = new THREE.Skeleton([new THREE.Bone()])), o.bindMatrix);
      m.map = kind.map; m.visible = true; m.colorWrite = m.depthWrite = false;
      twin.receiveShadow = o.receiveShadow; twin.frustumCulled = false;
      stage.add(twin);
      renderer.autoClear = false;
      rehearsing = true;
      stock.call(renderer, stage, stageCamera);
      if (m.program) numbered(m.program);
      stage.remove(twin);
    } finally { rehearsing = false; Math.random = random; renderer.autoClear = clear; }
    return kinds.length > 0;
  };
}
