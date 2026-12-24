// SPDX-License-Identifier: GPL-3.0-or-later
// node rays_test.js THREE.MIN.JS: rays with js/74-rays.js hit what they hit with three.js alone, to the last bit: random
// meshes with common edges, rays through their corners and edges, past them, and in other directions.
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm'), assert = require('assert');
const c = { console };
c.self = c.window = c.G = c;
vm.createContext(c);
vm.runInContext(fs.readFileSync(process.argv[2], 'utf8'), c);
const T = c.THREE, stock = T.Mesh.prototype.raycast;
vm.runInContext(fs.readFileSync(path.join(__dirname, '../../../android/app/src/main/js/74-rays.js'), 'utf8') + '\nfastRays(THREE);', c);
const quick = T.Mesh.prototype.raycast;
let seed = 7;
const r = () => (seed = (seed * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff;

function hits(mesh, how, o, d) {
  T.Mesh.prototype.raycast = how;
  return new T.Raycaster(o, d).intersectObject(mesh).map((h) => {
    assert(h.object === mesh);
    return [h.distance, h.point.x, h.point.y, h.point.z, h.faceIndex, h.face.a, h.face.b, h.face.c, h.face.normal.x, h.face.normal.y, h.face.normal.z,
      h.uv.x, h.uv.y];
  });
}
let rays = 0, found = 0;
for (let k = 0; k < 60; k++) {
  const n = 5 + (r() * 200 | 0), p = [], uv = [], index = [];
  for (let i = 0; i < n; i++) { p.push(Math.round(r() * 60 - 30) * (k % 2 ? 1 : 7.3), r() * 40, Math.round(r() * 60 - 30) * 3.1); uv.push(r(), r()); }
  for (let i = 0; i < 400; i++) index.push(r() * n | 0, r() * n | 0, r() * n | 0);
  const g = new T.BufferGeometry();
  g.addAttribute('position', new T.Float32BufferAttribute(p, 3)); g.addAttribute('uv', new T.Float32BufferAttribute(uv, 2)); g.setIndex(index);
  const mesh = new T.Mesh(g, new T.MeshBasicMaterial({ side: k % 3 }));
  if (k % 4 === 1) { mesh.position.set(r() * 20, r(), -r() * 9); mesh.scale.set(0.1 + r() * 20, 3, 0.1 + r() * 20); }
  if (k % 10 === 9) { mesh.position.set(3, 0, 1); mesh.rotation.y = 1; }
  mesh.updateMatrixWorld();
  for (let i = 0; i < 300; i++) {
    if (i === 200) { const a = g.attributes.position; for (let j = 0; j < n; j++) a.setX(j, a.getX(j) * 1.5); a.needsUpdate = true; g.boundingSphere = null; }
    const a = r() * n | 0, b = r() * n | 0, t = i % 3 ? i % 3 === 1 ? 0 : 0.5 : r() * 1.4 - 0.2, at = g.attributes.position;
    const o = new T.Vector3(at.getX(a) + (at.getX(b) - at.getX(a)) * t, i % 7 ? 100 : 20, at.getZ(a) + (at.getZ(b) - at.getZ(a)) * t);
    if (k % 10 !== 9) { o.x = o.x * mesh.scale.x + mesh.position.x; o.z = o.z * mesh.scale.z + mesh.position.z; }
    const d = i % 11 === 0 ? new T.Vector3(r() - 0.5, -1, r() - 0.5).normalize() : new T.Vector3(0, i % 13 ? -1 : 1, 0);
    const one = hits(mesh, stock, o, d), two = hits(mesh, quick, o, d);
    assert.deepStrictEqual(two, one);
    rays++; found += one.length;
  }
}
assert(found > rays);
console.log(`ok   rays: ${rays}, with ${found} hits, all the same to the last bit`);
