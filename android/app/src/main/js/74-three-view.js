// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: the camera
// What of the camera draws depend on. stamp: the frame it changed in last.
function ThreeView(THREE) {
  this.stamp = 0;
  this.floats = new Float32Array(35);          // view, projection, position: kFrame in gl_replay.cc
  this.screen = new THREE.Matrix4(); this.frustum = new THREE.Frustum();
  this.inverse = new Float64Array(16); this.projection = new Float64Array(16);
  this.at = new THREE.Vector3();
}
function same16(a, b) { for (var i = 0; i < 16; i++) if (a[i] !== b[i]) return false; return true; }
ThreeView.prototype.update = function (camera, now) {
  camera.updateMatrixWorld();
  var i = camera.matrixWorldInverse.elements, p = camera.projectionMatrix.elements, f = this.floats, at = this.at;
  if (this.stamp && same16(i, this.inverse) && same16(p, this.projection)) return;
  this.stamp = now;
  this.inverse.set(i); this.projection.set(p);
  f.set(i, 0); f.set(p, 16);
  at.setFromMatrixPosition(camera.matrixWorld);
  f[32] = at.x; f[33] = at.y; f[34] = at.z;
  this.screen.multiplyMatrices(camera.projectionMatrix, camera.matrixWorldInverse);
  this.frustum.setFromMatrix(this.screen);
};
