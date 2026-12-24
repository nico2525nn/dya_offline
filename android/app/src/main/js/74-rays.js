// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ rays straight down
// When a ball is hit the game works out its whole flight in one frame, and asks three.js at every step how high the stadium
// is below it: up to some hundred rays, each tried with all of its triangles. The first time in a session, with code that
// V8 has not compiled yet, that frame took 36 ms on the Xperia. A ray straight down can only hit what lies
// under its x and z, so three.js is only given those triangles; the hits are its own.
var RAY_CELLS = 24;                            // along x and z
var RAY_ROOM = 1e-3;                           // more than any rounding in three.js' own test
var rayGrids = new WeakMap();                  // geometry -> its grid
function RayGrid(g) {
  var p = this.position = g.attributes.position, index = this.index = g.index, n = index.count, i, x, z;
  this.versions = [p.version, index.version];
  this.x0 = this.z0 = Infinity;
  var x1 = -Infinity, z1 = -Infinity;
  for (i = 0; i < p.count; i++) {
    x = p.getX(i); z = p.getZ(i);
    if (!isFinite(x + z)) return;              // cells stays null
    this.x0 = Math.min(this.x0, x); x1 = Math.max(x1, x); this.z0 = Math.min(this.z0, z); z1 = Math.max(z1, z);
  }
  this.x0 -= RAY_ROOM; this.z0 -= RAY_ROOM;
  this.dx = (x1 + RAY_ROOM - this.x0) / RAY_CELLS; this.dz = (z1 + RAY_ROOM - this.z0) / RAY_CELLS;
  this.cells = []; this.flat = new Float64Array(index.count * 2);   // x and z of every triangle's corners
  for (i = 0; i < RAY_CELLS * RAY_CELLS; i++) this.cells.push([]);   // numbers of triangles, in three.js' order
  for (i = 0; i + 2 < n; i += 3) {
    var a = index.getX(i), b = index.getX(i + 1), c = index.getX(i + 2);
    var ax = p.getX(a), bx = p.getX(b), cx = p.getX(c), az = p.getZ(a), bz = p.getZ(b), cz = p.getZ(c);
    this.flat.set([ax, az, bx, bz, cx, cz], i * 2);
    var right = this.column(Math.max(ax, bx, cx) + RAY_ROOM), far = this.row(Math.max(az, bz, cz) + RAY_ROOM);
    for (z = this.row(Math.min(az, bz, cz) - RAY_ROOM); z <= far; z++)
      for (x = this.column(Math.min(ax, bx, cx) - RAY_ROOM); x <= right; x++) this.cells[z * RAY_CELLS + x].push(i / 3);
  }
}
RayGrid.prototype.cells = null;
RayGrid.prototype.column = function (x) { return Math.max(0, Math.min(RAY_CELLS - 1, Math.floor((x - this.x0) / this.dx))); };
RayGrid.prototype.row = function (z) { return Math.max(0, Math.min(RAY_CELLS - 1, Math.floor((z - this.z0) / this.dz))); };
// The triangles of a cell that may have x, z in them: those that do not have it clearly outside of an edge.
RayGrid.prototype.under = function (x, z) {
  var cell = this.cells[this.row(z) * RAY_CELLS + this.column(x)], f = this.flat, few = [];
  for (var n = 0; n < cell.length; n++) {
    var i = cell[n] * 6, ax = f[i] - x, az = f[i + 1] - z, bx = f[i + 2] - x, bz = f[i + 3] - z, cx = f[i + 4] - x, cz = f[i + 5] - z;
    var a = ax * bz - az * bx, b = bx * cz - bz * cx, c = cx * az - cz * ax;
    if (!(a < -RAY_ROOM && (b > RAY_ROOM || c > RAY_ROOM) || a > RAY_ROOM && (b < -RAY_ROOM || c < -RAY_ROOM) ||
        b < -RAY_ROOM && c > RAY_ROOM || b > RAY_ROOM && c < -RAY_ROOM)) few.push(cell[n]);
  }
  return few;
};
RayGrid.prototype.good = function (g) {
  return this.position === g.attributes.position && this.index === g.index && this.versions[0] === this.position.version && this.versions[1] === this.index.version;
};
function rayGridOf(g) {
  var grid = rayGrids.get(g);
  if (!grid || !grid.good(g)) rayGrids.set(g, grid = new RayGrid(g));
  return grid;
}
// Whether a grid can stand for the object: moved and made larger along the axes only (what is below stays below), all of it
// drawn with one material.
function rayPlain(o) {
  var g = o.geometry, m = o.matrixWorld.elements;
  if (!g || !g.isBufferGeometry || !g.index || !g.attributes.position || g.morphAttributes.position || !o.material || Array.isArray(o.material) ||
      g.drawRange.start !== 0 || g.drawRange.count !== Infinity) return false;
  for (var i = 0; i < 16; i++) if (i < 12 && (i % 5 === 0 ? !(m[i] > 0) : m[i] !== 0)) return false;
  return m[15] === 1;
}
function fastRays(THREE) {
  var stock = THREE.Mesh.prototype.raycast;
  THREE.Mesh.prototype.raycast = function (raycaster, hits) {
    var d = raycaster.ray.direction, o = raycaster.ray.origin, grid, g = this.geometry;
    if (d.x !== 0 || d.z !== 0 || !rayPlain(this) || (grid = rayGridOf(g)).cells === null) return stock.call(this, raycaster, hits);
    if (g.boundingSphere === null) g.computeBoundingSphere();   // as three.js does
    var m = this.matrixWorld.elements, few = grid.under((o.x - m[12]) / m[0], (o.z - m[14]) / m[10]), index = grid.index, from = hits.length;
    if (few.length === 0) return;
    stock.call({
      material: this.material, matrixWorld: this.matrixWorld, morphTargetInfluences: this.morphTargetInfluences,
      geometry: { isBufferGeometry: true, boundingSphere: g.boundingSphere, boundingBox: g.boundingBox, attributes: g.attributes, morphAttributes: g.morphAttributes,
        groups: g.groups, drawRange: g.drawRange,
        index: { count: few.length * 3, getX: function (i) { return index.getX(few[i / 3 | 0] * 3 + i % 3); } } }
    }, raycaster, hits);
    for (; from < hits.length; from++) { hits[from].object = this; hits[from].faceIndex = few[hits[from].faceIndex]; }
  };
}
// While the title is up: the grid, and some rays so that V8 knows this code when the first ball flies. True: call again.
var raysDone = 0;
function raysAhead() {
  var s = G.game_stadium;
  if (!s || !s.isMesh || !rayPlain(s) || rayGridOf(s.geometry).cells === null) return false;
  var grid = rayGridOf(s.geometry), m = s.matrixWorld.elements, down = new G.THREE.Vector3(0, -1, 0);
  for (var end = raysDone + 20; raysDone < end; raysDone++) {
    var x = grid.x0 + grid.dx * RAY_CELLS * (raysDone * 0.618 % 1), z = grid.z0 + grid.dz * RAY_CELLS * (raysDone * 0.414 % 1);
    new G.THREE.Raycaster(new G.THREE.Vector3(x * m[0] + m[12], 100, z * m[10] + m[14]), down).intersectObject(s);
  }
  return raysDone < 200;
}
