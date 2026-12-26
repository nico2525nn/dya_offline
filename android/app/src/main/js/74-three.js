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
var uploadAhead = null, rehearse = null;
function installThree(THREE) {
  if (!THREE || THREE.REVISION !== '109' || !H.glReplay) return;
  var Renderer = THREE.WebGLRenderer;
  THREE.WebGLRenderer = function (parameters) { var r = new Renderer(parameters); fastRenderer(THREE, r); return r; };
  THREE.WebGLRenderer.prototype = Renderer.prototype;
}

function fastRenderer(THREE, renderer) {
  var stock = renderer.render, gl = renderer.getContext(), props = renderer.properties;
  var O3 = THREE.Object3D.prototype, NOTHING = O3.onBeforeRender, NOTHING2 = O3.onAfterRender;
  var DRAW = 57, FRAME = 35;                   // floats, see kDynamic in gl_replay.cc
  var stats = { fast: 0, slow: 0, why: {} };
  if (BOOT.debug) { G.__threeFast = stats; stats.later = function (on) { everybody(); laterPlayers = on; return players.filter(function (p) { return p.unseen; }).length; }; }
  stats.on = true;

  // what the page did behind the records' back: `graph` other objects, `touched` matrices computed
  // elsewhere, `epoch` anything draws depend on that is not compared one by one
  var graph = 1, touched = true, epoch = 1, inside = false;
  function hook(o, name, before) {
    var f = o[name];
    if (typeof f === 'function') o[name] = function () { before(this); return f.apply(this, arguments); };
  }
  hook(O3, 'add', function () { graph++; });
  hook(O3, 'remove', function () { graph++; });
  var foreign = function (o) {
    if (inside || !recOf.has(o)) return;
    touched = true;
    if (players.some(function (p) { return p.unseen || p.pending; })) look(o);
  };
  function look(o) {
    var p = playerOf(o);
    if (p) p.settle(worlds); else players.forEach(function (q) { q.settle(worlds); });
  }
  hook(O3, 'updateMatrixWorld', foreign);
  hook(O3, 'updateWorldMatrix', foreign);
  ['addAttribute', 'setAttribute', 'removeAttribute', 'deleteAttribute', 'setIndex', 'addGroup', 'clearGroups'].forEach(function (k) {
    hook(THREE.BufferGeometry.prototype, k, function () { epoch++; });
  });
  ['setSize', 'setPixelRatio', 'setViewport', 'setScissor', 'setScissorTest', 'setClearColor', 'setClearAlpha', 'setDrawingBufferSize',
    'setRenderTarget', 'setFramebuffer', 'forceContextRestore'].forEach(function (k) { hook(renderer, k, function () { epoch++; }); });

  // ---- the scene's objects, parents before children
  var recs = [], recOf = new Map(), nodes = [], T = new Float64Array(0), flatScene = null, flatGraph = 0, flatPlayers = 0, now = 0;
  function Rec(o, parent) {
    this.o = o; this.parent = parent; this.children = o.children; this.count = o.children.length;
    this.pos = o.position; this.quat = o.quaternion; this.scl = o.scale; this.m = o.matrix; this.w = o.matrixWorld;
    this.auto = o.matrixAutoUpdate; this.last = o.matrixAutoUpdate ? null : new Float64Array(16);
    this.skin = !!o.isSkinnedMesh; this.bind = null;
    this.kind = o.isMesh && !o.isInstancedMesh ? 3 : o.isGroup ? 1 : o.isLight ? 2 :
      o.isSprite || o.isLOD || o.isImmediateRenderObject || o.isLine || o.isPoints || o.isInstancedMesh ? 4 : 0;
    this.stamp = 0;                            // when its world matrix changed last
    this.changed = true;
    this.up = null; this.end = 0; this.group = 0;   // among nodes: parent, end of its subtree, groupOrder
    // drawing
    this.id = o.id; this.z = 0; this.order = 0; this.program = 0; this.mat = null;
    this.seen = -1; this.camera = -1; this.radius = 0; this.cx = 0; this.cy = 0; this.cz = 0; this.inside = false;
    this.zAt = -1; this.zCam = -1;
    this.kept = null;                          // the draw kept for it
    this.floatsAt = -1; this.floatsCam = -1; this.slot = -1;
    this.player = null;                        // whose root it is (73-mixer.js)
    this.mirrored = false; this.mirrorAt = -1;
  }
  function flatten(scene) {
    players.forEach(function (p) { p.settle(null); p.unseen = false; });
    recs = []; nodes = []; players = [];
    var old = recOf, whose = null;
    recOf = new Map();
    (function walk(o, parent, up) {
      var r = new Rec(o, parent), i = recs.length, was = old.get(o), at = nodes.length;
      if (was) { r.kept = was.kept; was.kept = null; }
      recs.push(r); recOf.set(o, r); nodes.push(r); r.up = up;
      if (whose === null && o.__dyaPlayer !== undefined) { whose = r.player = o.__dyaPlayer; whose.first = i; players.push(whose); }
      var used = r.kind !== 0;
      for (var k = 0; k < o.children.length; k++) used = walk(o.children[k], i, r) || used;
      if (r.player !== null) { whose.end = recs.length; whose.reach = -1; whose = null; }
      if (used) r.end = nodes.length; else nodes.length = at;   // nothing below it is drawn (most bones)
      return used;
    })(scene, -1, null);
    old.forEach(function (r) { if (r.kept) { H.glForget(r.kept.id); r.kept = null; } });
    T = new Float64Array(recs.length * 10);
    flatScene = scene; flatGraph = graph; flatPlayers = playersMade; touched = true;
    slots.length = 0;
  }
  function same16(a, b) { for (var i = 0; i < 16; i++) if (a[i] !== b[i]) return false; return true; }

  // An object's matrices, if it moved or must be.
  function place(i, must, all) {
    var r = recs[i], changed = must, k = i * 10, t = T;
    if (r.auto) {
      var p = r.pos, q = r.quat, s = r.scl;
      if (all || p.x !== t[k] || p.y !== t[k + 1] || p.z !== t[k + 2] || q._x !== t[k + 3] || q._y !== t[k + 4] ||
          q._z !== t[k + 5] || q._w !== t[k + 6] || s.x !== t[k + 7] || s.y !== t[k + 8] || s.z !== t[k + 9]) {
        t[k] = p.x; t[k + 1] = p.y; t[k + 2] = p.z; t[k + 3] = q._x; t[k + 4] = q._y;
        t[k + 5] = q._z; t[k + 6] = q._w; t[k + 7] = s.x; t[k + 8] = s.y; t[k + 9] = s.z;
        r.m.compose(p, q, s);
        changed = true;
      }
    } else if (all || !same16(r.m.elements, r.last)) { r.last.set(r.m.elements); changed = true; }
    if (!changed && r.parent >= 0) changed = recs[r.parent].changed;
    r.changed = changed;
    if (!changed) return;
    if (r.parent < 0) r.w.copy(r.m); else r.w.multiplyMatrices(recs[r.parent].w, r.m);
    r.stamp = now;
    if (r.skin) {
      var o = r.o;
      o.matrixWorldNeedsUpdate = false;
      if (o.bindMode === 'attached') o.bindMatrixInverse.getInverse(r.w);
      else if (o.bindMode === 'detached') o.bindMatrixInverse.getInverse(o.bindMatrix);
      else touched = true;
    }
  }
  function worlds(p) { for (var i = p.first + 1; i < p.end; i++) place(i, true, false); }
  worldsOf = worlds;

  // ---- players nobody sees (73-mixer.js)
  // How far from its root anything of a player can be drawn, whatever its actions do: along the bones the longest
  // position any key has, times the largest scales. Keys are only mixed with one another and with what was there.
  // The keys never change, so their longest is looked for once; what a player has of them is put together again
  // when it got another action or the scene another object.
  var longest = new WeakMap();                 // key values -> the longest of them
  function longestOf(values, from, to, scale) {
    var most = 0, j;
    if (scale) for (j = from; j + 2 < to; j += 3) most = Math.max(most, Math.abs(values[j]), Math.abs(values[j + 1]), Math.abs(values[j + 2]));
    else for (j = from; j + 2 < to; j += 3)
      most = Math.max(most, Math.sqrt(values[j] * values[j] + values[j + 1] * values[j + 1] + values[j + 2] * values[j + 2]));
    return most;
  }
  function Limits(p) {
    var m = p.mixer, of = this.of = new Map();
    this.graph = flatGraph; this.actions = m._actions.slice(); this.bindings = m._bindings.length; this.moving = [];
    function limit(node) { var l = of.get(node); if (!l) of.set(node, l = { position: 0, scale: 0, nowPosition: 0, nowScale: 0 }); return l; }
    m._bindings.forEach(function (b) {
      var name = b.binding.parsedPath.propertyName;
      if (name === 'position' || name === 'scale') this.moving.push({ of: limit(b.binding.node), scale: name === 'scale', mixer: b });
    }, this);
    m._actions.forEach(function (a) {
      a._propertyBindings.forEach(function (b, n) {
        var name = b.binding.parsedPath.propertyName;
        if (name !== 'position' && name !== 'scale') return;
        var s = a._interpolants[n].sampleValues, l = limit(b.binding.node), most = longest.get(s);
        if (most === undefined) longest.set(s, most = longestOf(s, 0, s.length, name === 'scale'));
        l[name] = Math.max(l[name], most);
      });
    });
  }
  Limits.prototype.good = function (m) {
    if (this.graph !== flatGraph || this.bindings !== m._bindings.length || this.actions.length !== m._actions.length) return false;
    for (var i = 0; i < this.actions.length; i++) if (this.actions[i] !== m._actions[i] && this.actions.indexOf(m._actions[i]) < 0) return false;
    return true;
  };
  function reachOf(p) {
    if (p.limits === null || !p.limits.good(p.mixer)) p.limits = new Limits(p);
    var most = p.limits.of, moving = p.limits.moving, i, k;
    for (i = 0; i < moving.length; i++) { moving[i].of.nowPosition = 0; moving[i].of.nowScale = 0; }
    for (i = 0; i < moving.length; i++) {
      var x = moving[i], now = longestOf(x.mixer.buffer, 0, x.mixer.buffer.length, x.scale);
      if (x.scale) x.of.nowScale = now; else x.of.nowPosition = now;
    }
    var far = 0;
    for (i = p.first; i < p.end; i++) {
      var r = recs[i], o = r.o;
      if (r.kind === 0 || r.kind === 1 || o.visible === false) continue;
      if (r.kind !== 3 || !o.frustumCulled || o.onBeforeRender !== NOTHING) return Infinity;
      var g = o.geometry;
      if (g.boundingSphere === null) g.computeBoundingSphere();
      var d = g.boundingSphere.center.length() + g.boundingSphere.radius;
      for (k = i; k !== p.first; k = recs[k].parent) {
        var a = recs[k], m = most.get(a.o);
        if (!a.auto) return Infinity;
        d = d * Math.max(Math.abs(a.scl.x), Math.abs(a.scl.y), Math.abs(a.scl.z), m ? Math.max(m.scale, m.nowScale) : 0) * 1.001 +
          Math.max(a.pos.length(), m ? Math.max(m.position, m.nowPosition) : 0);
      }
      far = Math.max(far, d);
    }
    return far * 1.001;
  }
  var around = new THREE.Sphere();
  function seen(p) {
    for (var i = p.first; i >= 0; i = recs[i].parent) if (recs[i].o.visible === false) return false;
    if (p.reach < 0) p.reach = reachOf(p);
    var w = recs[p.first].w;
    around.center.setFromMatrixPosition(w);
    around.radius = p.reach * w.getMaxScaleOnAxis();
    return !(around.radius < Infinity) || frustum.intersectsSphere(around);
  }

  // False: the records are not of this scene as it is now.
  function updateMatrices() {
    var all = touched, n = recs.length, until = 0;
    touched = false;
    if (all) players.forEach(function (p) { p.settle(null); p.unseen = false; });
    // children changed without add() or remove() (nobody does): each object is looked at every 16th frame
    for (var j = now & 15; j < n; j += 16) if (recs[j].children.length !== recs[j].count) return false;
    for (var i = 0; i < n; i++) {
      place(i, all || i < until, all);
      var p = recs[i].player;
      if (p === null || all || !laterPlayers) continue;
      if (p.touched || seen(p)) {
        if (p.behind) until = p.end;
        if (p.pending) p.turn(false);
        p.unseen = p.pending = p.behind = p.noted = false;
      } else {
        p.unseen = p.behind = true;
        if (p.pending) p.note(); else p.noted = false;
        i = p.end - 1;
      }
    }
    return true;
  }
  // three.js is going to look at everybody
  function everybody() { players.forEach(function (p) { if (p.unseen) { p.settle(worlds); p.unseen = false; } }); }

  // ---- what draws were made from
  // materials: everything of them that reaches a program's choice, GL state or uniforms
  var KEYS = ['type', 'transparent', 'blending', 'blendSrc', 'blendDst', 'blendEquation', 'blendSrcAlpha', 'blendDstAlpha',
    'blendEquationAlpha', 'depthFunc', 'depthTest', 'depthWrite', 'colorWrite', 'side', 'alphaTest', 'premultipliedAlpha',
    'dithering', 'opacity', 'fog', 'lights', 'wireframe', 'wireframeLinewidth', 'vertexColors', 'vertexTangents', 'flatShading',
    'skinning', 'morphTargets', 'morphNormals', 'precision', 'polygonOffset', 'polygonOffsetFactor', 'polygonOffsetUnits',
    'stencilWrite', 'stencilFunc', 'stencilRef', 'stencilFuncMask', 'stencilWriteMask', 'stencilFail', 'stencilZFail', 'stencilZPass', 'clippingPlanes',
    'roughness', 'metalness', 'emissiveIntensity', 'envMapIntensity', 'refractionRatio', 'reflectivity', 'combine',
    'map', 'lightMap', 'lightMapIntensity', 'aoMap', 'aoMapIntensity', 'emissiveMap', 'bumpMap', 'bumpScale', 'normalMap',
    'normalMapType', 'displacementMap', 'displacementScale', 'displacementBias', 'roughnessMap', 'metalnessMap', 'alphaMap',
    'specularMap', 'envMap'];
  var MAPS = ['map', 'lightMap', 'aoMap', 'emissiveMap', 'bumpMap', 'normalMap', 'displacementMap', 'roughnessMap', 'metalnessMap',
    'alphaMap', 'specularMap', 'envMap'];
  function TexNote(t) {
    this.t = t; this.version = t.version; this.ox = t.offset.x; this.oy = t.offset.y; this.rx = t.repeat.x; this.ry = t.repeat.y;
    this.cx = t.center.x; this.cy = t.center.y; this.rot = t.rotation; this.auto = t.matrixAutoUpdate; this.enc = t.encoding;
    this.uploaded = props.get(t).__version === t.version && t.matrixAutoUpdate;
  }
  TexNote.prototype.same = function () {
    var t = this.t;
    return this.uploaded && t.version === this.version && t.offset.x === this.ox && t.offset.y === this.oy && t.repeat.x === this.rx &&
      t.repeat.y === this.ry && t.center.x === this.cx && t.center.y === this.cy && t.rotation === this.rot && t.encoding === this.enc &&
      t.matrixAutoUpdate === this.auto;
  };
  // Straight-line code for the comparison: a loop over names is a dictionary lookup per property.
  var sameKeys = new Function('m', 'v', 'return ' + KEYS.map(function (k, i) { return 'm.' + k + ' === v[' + i + ']'; }).join(' && '));
  function MatNote(m) {
    this.m = m; this.v = KEYS.map(function (k) { return m[k]; });
    this.known = m.isMeshStandardMaterial && !m.isMeshPhysicalMaterial || m.isMeshBasicMaterial;
    this.r = m.color.r; this.g = m.color.g; this.b = m.color.b;
    this.e = m.emissive || null; this.er = this.e ? m.emissive.r : 0; this.eg = this.e ? m.emissive.g : 0; this.eb = this.e ? m.emissive.b : 0;
    this.tex = MAPS.filter(function (k) { return m[k]; }).map(function (k) { return new TexNote(m[k]); });
    this.checked = -1; this.good = false;
  }
  function sameMaterial(n) {
    if (n.checked === now) return n.good;
    n.checked = now;
    var m = n.m, c = m.color, e = n.e;
    var ok = n.known && m.needsUpdate === false && c.r === n.r && c.g === n.g && c.b === n.b &&
      (e === null || m.emissive === e && e.r === n.er && e.g === n.eg && e.b === n.eb) && sameKeys(m, n.v);
    for (var i = 0; ok && i < n.tex.length; i++) ok = n.tex[i].same();
    return n.good = ok;
  }
  function version(a) { return a.isInterleavedBufferAttribute ? a.data.version : a.version; }
  // Geometry objects (three.js's older kind) are drawn as the BufferGeometry made of them, until one of these says otherwise
  function settled(g) {
    return !(g.verticesNeedUpdate || g.elementsNeedUpdate || g.uvsNeedUpdate || g.normalsNeedUpdate || g.colorsNeedUpdate ||
      g.groupsNeedUpdate || g.lineDistancesNeedUpdate);
  }
  function GeoNote(geometry) {
    var g = this.b = geometry.isGeometry ? geometry._bufferGeometry : geometry;
    this.g = geometry; this.old = !!geometry.isGeometry; this.attributes = g.attributes; this.index = g.index; this.start = g.drawRange.start; this.count = g.drawRange.count;
    this.list = []; this.versions = [];
    for (var k in g.attributes) { this.list.push(g.attributes[k]); }
    if (g.index) this.list.push(g.index);
    for (var i = 0; i < this.list.length; i++) this.versions.push(version(this.list[i]));
    this.checked = -1; this.good = false;
  }
  function sameGeometry(n) {
    if (n.checked === now) return n.good;
    n.checked = now;
    var g = n.b, ok = (!n.old || n.g._bufferGeometry === g && settled(n.g)) && g.attributes === n.attributes && g.index === n.index && g.drawRange.start === n.start && g.drawRange.count === n.count;
    for (var i = 0; ok && i < n.list.length; i++) ok = version(n.list[i]) === n.versions[i];
    return n.good = ok;
  }
  var notes = new WeakMap();                   // material or geometry -> its note, renewed when it changed
  function note(x, same, Kind) {
    var n = notes.get(x);
    if (!n || !same(n)) { n = new Kind(x); notes.set(x, n); }
    return n;
  }
  function Kept(id, r) {
    var o = r.o;
    this.id = id; this.epoch = epoch;
    this.mat = note(o.material, sameMaterial, MatNote); this.geo = note(o.geometry, sameGeometry, GeoNote);
    this.shadow = o.receiveShadow; this.mirrored = mirrored(r); this.mode = o.drawMode; this.skeleton = o.skeleton || null;
  }
  function mirrored(r) {
    if (r.mirrorAt !== r.stamp) { r.mirrorAt = r.stamp; r.mirrored = r.w.determinant() < 0; }
    return r.mirrored;
  }
  // the frame: what is the same for all draws
  var frameNote = null;
  function frameValues(scene) {
    var f = scene.fog, b = scene.background, c = renderer.domElement;
    return [epoch, b, b.r, b.g, b.b, f, f ? f.color.r : 0, f ? f.color.g : 0, f ? f.color.b : 0, f ? f.near : 0, f ? f.far : 0, f ? f.density : 0,
      c.width, c.height, renderer.toneMapping, renderer.toneMappingExposure, renderer.toneMappingWhitePoint, renderer.gammaFactor,
      renderer.gammaInput, renderer.gammaOutput, renderer.physicallyCorrectLights, renderer.autoClearColor, renderer.autoClearDepth,
      renderer.autoClearStencil];
  }
  function sameList(a, b) { if (!b || a.length !== b.length) return false; for (var i = 0; i < a.length; i++) if (a[i] !== b[i]) return false; return true; }
  function plain(scene, camera) {
    return camera && camera.isPerspectiveCamera && camera.parent === null && camera.children.length === 0 && scene.isScene && scene.parent === null &&
      scene.autoUpdate === true && scene.overrideMaterial === null && scene.background !== null && scene.background.isColor === true &&
      scene.onAfterRender === NOTHING2 && renderer.getRenderTarget() === null && renderer.clippingPlanes.length === 0 &&
      renderer.localClippingEnabled === false && renderer.sortObjects === true && renderer.autoClear === true &&
      renderer.shadowMap.enabled === false && !(renderer.vr && renderer.vr.enabled) && !(renderer.xr && renderer.xr.enabled);
  }

  // ---- the camera
  var camStamp = 0, camInverse = new Float64Array(16), camProjection = new Float64Array(16);
  var frameFloats = new Float32Array(FRAME), screen = new THREE.Matrix4(), frustum = new THREE.Frustum(), v3 = new THREE.Vector3();
  function updateCamera(camera) {
    camera.updateMatrixWorld();
    var i = camera.matrixWorldInverse.elements, p = camera.projectionMatrix.elements;
    if (camStamp && same16(i, camInverse) && same16(p, camProjection)) return;
    camStamp = now;
    camInverse.set(i); camProjection.set(p);
    frameFloats.set(i, 0); frameFloats.set(p, 16);
    v3.setFromMatrixPosition(camera.matrixWorld);
    frameFloats[32] = v3.x; frameFloats[33] = v3.y; frameFloats[34] = v3.z;
    screen.multiplyMatrices(camera.projectionMatrix, camera.matrixWorldInverse);
    frustum.setFromMatrix(screen);
  }

  // ---- the visible objects in drawing order, as WebGLRenderer's projectObject and WebGLRenderList do it
  var opaque = [], transparent = [], lights = [], lightNote = null, skeletons = [];
  function byState(a, b) {
    return a.group !== b.group ? a.group - b.group : a.order !== b.order ? a.order - b.order :
      a.program !== b.program ? a.program - b.program : a.mat.id !== b.mat.id ? a.mat.id - b.mat.id : a.z !== b.z ? a.z - b.z : a.id - b.id;
  }
  function byDepth(a, b) {
    return a.group !== b.group ? a.group - b.group : a.order !== b.order ? a.order - b.order : a.z !== b.z ? b.z - a.z : a.id - b.id;
  }
  function sort(list, by) { for (var i = 1; i < list.length; i++) if (by(list[i - 1], list[i]) > 0) { list.sort(by); return; } }
  function collect(camera) {
    opaque.length = transparent.length = lights.length = skeletons.length = 0;
    var mask = camera.layers.mask, n = nodes.length;
    for (var i = 0; i < n;) {
      var r = nodes[i], o = r.o;
      if (o.visible === false || r.player !== null && r.player.unseen) { i = r.end; continue; }
      i++;
      r.group = r.up ? r.up.group : 0;
      if (r.kind === 0 || (o.layers.mask & mask) === 0) continue;
      if (r.kind === 1) { r.group = o.renderOrder; continue; }
      if (r.kind === 2) { if (!o.isAmbientLight) return 'light'; lights.push(o, o.color.r, o.color.g, o.color.b, o.intensity); continue; }
      if (r.kind === 4) return 'kind';
      var m = o.material, g = o.geometry;
      if (Array.isArray(m)) return 'materials';
      if (o.onBeforeRender !== NOTHING || o.onAfterRender !== NOTHING2 || o.morphTargetInfluences) return 'object';
      if (o.frustumCulled) {
        var s = g.boundingSphere;
        if (s === null) { g.computeBoundingSphere(); s = g.boundingSphere; }
        var c = s.center;
        if (r.seen !== r.stamp || r.camera !== camStamp || r.radius !== s.radius || r.cx !== c.x || r.cy !== c.y || r.cz !== c.z) {
          r.seen = r.stamp; r.camera = camStamp; r.radius = s.radius; r.cx = c.x; r.cy = c.y; r.cz = c.z;
          r.inside = frustum.intersectsObject(o);
        }
        if (!r.inside) continue;
      }
      if (!m.visible) continue;
      if (r.zAt !== r.stamp || r.zCam !== camStamp) { r.zAt = r.stamp; r.zCam = camStamp; r.z = v3.setFromMatrixPosition(r.w).applyMatrix4(screen).z; }
      r.order = o.renderOrder; r.mat = m; r.program = m.program ? m.program.id : -1;
      if (r.skin) skeletons.push(o.skeleton);
      (m.transparent === true ? transparent : opaque).push(r);
    }
    sort(opaque, byState); sort(transparent, byDepth);
    return null;
  }

  // ---- bones: one matrix texture per set of bones (Skeleton.update in the page, dya-offline-three-perf)
  function Bones(g) {
    this.g = g; this.recs = null; this.graph = 0; this.done = 0; this.checked = -1;
    this.source = H.glTextureSource(props.get(g.tex).__webglTexture, g.arr, g.size, g.size);
  }
  var uploads = [], bonesOf = new Map();
  function updateBones() {
    uploads.length = 0;
    for (var i = 0; i < skeletons.length; i++) {
      var s = skeletons[i], g = s.__dyaG;
      if (!g || s.boneTexture !== g.tex || props.get(g.tex).__webglTexture === undefined) return false;
      var b = bonesOf.get(g);
      if (!b) { b = new Bones(g); if (b.source === undefined) return false; bonesOf.set(g, b); }
      if (b.checked === now) continue;
      b.checked = now;
      if (b.graph !== flatGraph) { b.recs = g.bones.map(function (x) { return x ? recOf.get(x) : null; }); b.graph = flatGraph; b.done = 0; }
      var moved = b.done === 0;
      for (var k = 0; !moved && k < b.recs.length; k++) moved = !b.recs[k] || b.recs[k].stamp > b.done;
      b.done = now;
      if (!moved) continue;
      s.update();
      var p = props.get(g.tex);
      if (p.__version !== g.tex.version) { uploads.push(b.source); p.__version = g.tex.version; }
    }
    return true;
  }

  function notUploaded() {                   // so three.js does it
    bonesOf.forEach(function (b) { if (uploads.indexOf(b.source) >= 0) props.get(b.g.tex).__version = -1; });
  }

  // ---- a frame
  var cap = 0, ids = null, floats = null, slots = [], clearId = -1;
  function room(n) {
    if (n <= cap) return;
    cap = Math.max(64, n * 2); ids = new Int32Array(cap); floats = new Float32Array(cap * DRAW); slots.length = 0;
    H.glReplayArgs(ids, frameFloats, floats);
  }
  function put(r, i, camera) {
    if (slots[i] === r && r.slot === i && r.floatsAt === r.stamp && r.floatsCam === camStamp) return;
    slots[i] = r; r.slot = i; r.floatsAt = r.stamp; r.floatsCam = camStamp;
    var o = r.o, k = i * DRAW, f = floats, j, e;
    o.modelViewMatrix.multiplyMatrices(camera.matrixWorldInverse, r.w);
    o.normalMatrix.getNormalMatrix(o.modelViewMatrix);
    e = o.modelViewMatrix.elements; for (j = 0; j < 16; j++) f[k + j] = e[j];
    e = o.normalMatrix.elements; for (j = 0; j < 9; j++) f[k + 16 + j] = e[j];
    e = r.w.elements; for (j = 0; j < 16; j++) f[k + 25 + j] = e[j];
    if (r.skin) { e = o.bindMatrixInverse.elements; for (j = 0; j < 16; j++) f[k + 41 + j] = e[j]; }
  }
  function keptIsGood(r) {
    var k = r.kept, o = r.o;
    return k !== null && k.epoch === epoch && k.mat.m === o.material && k.geo.g === o.geometry && k.shadow === o.receiveShadow &&
      k.mode === o.drawMode && (!r.skin || k.skeleton === o.skeleton) && k.mirrored === mirrored(r) && sameMaterial(k.mat) && sameGeometry(k.geo);
  }
  function fast(scene, camera) {             // null when done, else why not
    var why = collect(camera);
    if (why) return why;
    if (clearId < 0 || !sameList(frameValues(scene), frameNote)) return 'frame';
    if (!sameList(lights, lightNote)) return 'lights';
    var i, a = opaque.length, n = a + transparent.length;
    for (i = 0; i < n; i++) if (!keptIsGood(i < a ? opaque[i] : transparent[i - a])) return 'draw';
    scene.onBeforeRender(renderer, scene, camera, null);   // counts frames for Skeleton.update
    if (!updateBones()) { notUploaded(); return 'bones'; }
    room(n + 1);
    ids[0] = clearId; slots[0] = null;
    for (i = 0; i < n; i++) {
      var r = i < a ? opaque[i] : transparent[i - a];
      ids[i + 1] = r.kept.id;
      put(r, i + 1, camera);
    }
    var ok = uploads.length === 0 ? H.glReplay(gl, n + 1) : H.glReplay.apply(H, [gl, n + 1].concat(uploads));
    if (ok) return null;
    notUploaded();
    return 'gone';
  }
  var broken = false, checked = 0, misses = 0;
  function slow(scene, camera, why) {
    everybody();
    // draws that never can be kept: do not write them down every time
    if (++misses > 60 && misses % 30) { withoutMatrices(scene, camera); return; }
    var got, i;
    H.glCapture(true);
    try { withoutMatrices(scene, camera); } finally { got = H.glCapture(false); }
    var list = renderer.renderLists.get(scene, camera), items = list.opaque.concat(list.transparent);
    var whole = got.length === items.length + 1 && got.indexOf(-1) < 0 && H.glIsClear(got[0]);
    if (whole && !collect(camera)) {
      var mine = opaque.concat(transparent);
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
    frameNote = frameValues(scene); lightNote = lights.slice();
    for (i = 0; i < items.length; i++) {
      var r = recOf.get(items[i].object);
      if (r.kept) H.glForget(r.kept.id);
      r.kept = new Kept(got[i + 1], r);
    }
  }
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
      if (!o.isMesh || !m || Array.isArray(m) || !new MatNote(m).known) return;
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
    if (!scene || !scene.isScene || !camera || !camera.isPerspectiveCamera || now > 0) return false;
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
  function withoutMatrices(scene, camera) {   // they are up to date
    scene.autoUpdate = false;
    try { stock.call(renderer, scene, camera); } finally { scene.autoUpdate = true; }
  }
  renderer.render = function (scene, camera) {
    if (broken || !stats.on || arguments.length > 2 || !plain(scene, camera)) { everybody(); touched = true; return stock.apply(renderer, arguments); }
    now++;
    inside = true;
    var why;
    try {
      updateCamera(camera);
      if (flatScene !== scene || flatGraph !== graph || flatPlayers !== playersMade || !updateMatrices()) { flatten(scene); updateMatrices(); }
      why = fast(scene, camera);
    } catch (e) {
      broken = true; inside = laterPlayers = false;
      everybody();
      H.log(2, 'fast rendering failed, three.js renders by itself: ' + (e && e.stack || e));
      return stock.call(renderer, scene, camera);
    }
    try {
      if (why === null) { stats.fast++; misses = 0; return; }
      stats.slow++; stats.why[why] = (stats.why[why] || 0) + 1;
      slow(scene, camera, why);
    } finally { inside = false; }
  };
}
