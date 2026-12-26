// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: players nobody sees
function threeReach(THREE, view) {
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
  function Limits(p, graph) {
    var m = p.mixer, of = this.of = new Map();
    this.graph = graph; this.actions = m._actions.slice(); this.bindings = m._bindings.length; this.moving = [];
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
  Limits.prototype.good = function (m, graph) {
    if (this.graph !== graph || this.bindings !== m._bindings.length || this.actions.length !== m._actions.length) return false;
    for (var i = 0; i < this.actions.length; i++) if (this.actions[i] !== m._actions[i] && this.actions.indexOf(m._actions[i]) < 0) return false;
    return true;
  };
  function reachOf(p, recs, graph) {
    if (p.limits === null || !p.limits.good(p.mixer, graph)) p.limits = new Limits(p, graph);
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
      if (r.kind !== 3 || !o.frustumCulled || o.onBeforeRender !== THREE.Object3D.prototype.onBeforeRender) return Infinity;
      var g = o.geometry;
      if (g.boundingSphere === null) g.computeBoundingSphere();
      var d = g.boundingSphere.center.length() + g.boundingSphere.radius;
      for (k = i; k !== p.first; k = recs[k].parent) {
        var a = recs[k], m = most.get(a.o);
        if (!a.o.matrixAutoUpdate) return Infinity;
        d = d * Math.max(Math.abs(a.scl.x), Math.abs(a.scl.y), Math.abs(a.scl.z), m ? Math.max(m.scale, m.nowScale) : 0) * 1.001 +
          Math.max(a.pos.length(), m ? Math.max(m.position, m.nowPosition) : 0);
      }
      far = Math.max(far, d);
    }
    return far * 1.001;
  }
  var around = new THREE.Sphere();
  // Whether anything of him may be in the picture. recs: the scene's objects, graph: which ones they are
  function seen(p, recs, graph) {
    for (var i = p.first; i >= 0; i = recs[i].parent) if (recs[i].o.visible === false) return false;
    if (p.reach < 0) p.reach = reachOf(p, recs, graph);
    var w = recs[p.first].w;
    around.center.setFromMatrixPosition(w);
    around.radius = p.reach * w.getMaxScaleOnAxis();
    return !(around.radius < Infinity) || view.frustum.intersectsSphere(around);
  }
  return { seen: seen };
}
