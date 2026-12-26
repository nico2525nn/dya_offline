// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: the objects and their matrices
// The scene's objects as a list, parents before children, with what is remembered of each. update() brings the world
// matrices up to date as three.js would, but computes only those of objects that moved or whose parent did, with
// three.js's own functions and so to the same bits. Players nobody sees are put off (73-mixer.js, 74-three-players.js).
function ThreeRecord(o, parent) {
  this.o = o; this.parent = parent; this.children = o.children; this.count = o.children.length;
  this.pos = o.position; this.quat = o.quaternion; this.scl = o.scale; this.m = o.matrix; this.w = o.matrixWorld;
  this.last = null;                          // the matrix, where the page sets it (matrixAutoUpdate false)
  this.skin = !!o.isSkinnedMesh;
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

function threeObjects(THREE, view) {
  var O3 = THREE.Object3D.prototype, reach = threeReach(THREE, view);
  var recs = [], recOf = new Map(), nodes = [], T = new Float64Array(0), flatScene = null, flatPlayers = 0;
  // now: the frame's number, by which everybody tells what is new. graph: which objects there are, a number too.
  // nodes: the records of those that can be drawn, and what they hang on. rendering: whoever calls is not the page
  var objects = { now: 0, graph: 0, recOf: recOf, nodes: nodes, rendering: false };

  // what the page did behind the records' back: other objects, matrices computed elsewhere
  var graph = 1, touched = true;
  threeHook(O3, 'add', function () { graph++; });
  threeHook(O3, 'remove', function () { graph++; });
  function foreign(o) {
    if (objects.rendering || !recOf.has(o)) return;
    touched = true;
    if (players.some(function (p) { return p.unseen || p.pending; })) look(o);
  }
  function look(o) {
    var p = playerOf(o);
    if (p) p.settle(worlds); else players.forEach(function (q) { q.settle(worlds); });
  }
  threeHook(O3, 'updateMatrixWorld', foreign);
  threeHook(O3, 'updateWorldMatrix', foreign);

  function flatten(scene) {
    players.forEach(function (p) { p.settle(null); p.unseen = false; });
    recs = []; nodes = objects.nodes = []; players = [];
    var old = recOf, whose = null;
    recOf = objects.recOf = new Map();
    (function walk(o, parent, up) {
      var r = new ThreeRecord(o, parent), i = recs.length, was = old.get(o), at = nodes.length;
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
    flatScene = scene; objects.graph = graph; flatPlayers = playersMade; touched = true;
  }

  // An object's matrices, if it moved or must be.
  function place(i, must, all) {
    var r = recs[i], changed = must, k = i * 10, t = T;
    if (r.o.matrixAutoUpdate) {
      r.last = null;
      var p = r.pos, q = r.quat, s = r.scl;
      if (all || p.x !== t[k] || p.y !== t[k + 1] || p.z !== t[k + 2] || q._x !== t[k + 3] || q._y !== t[k + 4] ||
          q._z !== t[k + 5] || q._w !== t[k + 6] || s.x !== t[k + 7] || s.y !== t[k + 8] || s.z !== t[k + 9]) {
        t[k] = p.x; t[k + 1] = p.y; t[k + 2] = p.z; t[k + 3] = q._x; t[k + 4] = q._y;
        t[k + 5] = q._z; t[k + 6] = q._w; t[k + 7] = s.x; t[k + 8] = s.y; t[k + 9] = s.z;
        r.m.compose(p, q, s);
        changed = true;
      }
    } else if (all || r.last === null || !same16(r.m.elements, r.last)) {
      if (r.last === null) { r.last = new Float64Array(16); t[k] = NaN; }   // compose it when that is wanted again
      r.last.set(r.m.elements);
      changed = true;
    }
    if (!changed && r.parent >= 0) changed = recs[r.parent].changed;
    r.changed = changed;
    if (!changed) return;
    if (r.parent < 0) r.w.copy(r.m); else r.w.multiplyMatrices(recs[r.parent].w, r.m);
    r.stamp = objects.now;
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

  // False: the records are not of this scene as it is now.
  function updateMatrices() {
    var all = touched, n = recs.length, until = 0;
    touched = false;
    if (all) players.forEach(function (p) { p.settle(null); p.unseen = false; });
    // children changed without add() or remove() (nobody does): each object is looked at every 16th frame
    for (var j = objects.now & 15; j < n; j += 16) if (recs[j].children.length !== recs[j].count) return false;
    for (var i = 0; i < n; i++) {
      place(i, all || i < until, all);
      var p = recs[i].player;
      if (p === null || all || !laterPlayers) continue;
      if (p.touched || reach.seen(p, recs, objects.graph)) {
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
  // Nothing is put off any more: three.js, or the page, is going to look at everybody.
  objects.settle = function () { players.forEach(function (p) { if (p.unseen) { p.settle(worlds); p.unseen = false; } }); };
  // The matrices are computed by somebody else now.
  objects.forget = function () { objects.settle(); touched = true; };
  objects.update = function (scene) {
    if (flatScene === scene && objects.graph === graph && flatPlayers === playersMade && updateMatrices()) return;
    flatten(scene);
    updateMatrices();
  };
  return objects;
}
