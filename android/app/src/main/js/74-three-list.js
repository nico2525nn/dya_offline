// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: what is drawn, and in which order
// The visible objects as WebGLRenderer's projectObject and WebGLRenderList find and sort them. collect() returns null,
// or what there is that is not known here.
function threeList(THREE, objects, view) {
  var NOTHING = THREE.Object3D.prototype.onBeforeRender, NOTHING2 = THREE.Object3D.prototype.onAfterRender;
  var opaque = [], transparent = [], lights = [], skeletons = [], v3 = new THREE.Vector3();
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
    var mask = camera.layers.mask, nodes = objects.nodes, n = nodes.length, stamp = view.stamp;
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
        if (r.seen !== r.stamp || r.camera !== stamp || r.radius !== s.radius || r.cx !== c.x || r.cy !== c.y || r.cz !== c.z) {
          r.seen = r.stamp; r.camera = stamp; r.radius = s.radius; r.cx = c.x; r.cy = c.y; r.cz = c.z;
          r.inside = view.frustum.intersectsObject(o);
        }
        if (!r.inside) continue;
      }
      if (!m.visible) continue;
      if (r.zAt !== r.stamp || r.zCam !== stamp) { r.zAt = r.stamp; r.zCam = stamp; r.z = v3.setFromMatrixPosition(r.w).applyMatrix4(view.screen).z; }
      r.order = o.renderOrder; r.mat = m; r.program = m.program ? m.program.id : -1;
      if (r.skin) skeletons.push(o.skeleton);
      (m.transparent === true ? transparent : opaque).push(r);
    }
    sort(opaque, byState); sort(transparent, byDepth);
    return null;
  }
  return { opaque: opaque, transparent: transparent, lights: lights, skeletons: skeletons, collect: collect };
}
