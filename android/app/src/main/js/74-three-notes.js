// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: what draws were made from
// A kept draw (gl_replay.cc) can be used again as long as everything it was made from is the same. Here that is written
// down, of materials, textures, geometries and the renderer, and compared.
function threeKnows(m) { return m.isMeshStandardMaterial && !m.isMeshPhysicalMaterial || m.isMeshBasicMaterial; }
function sameList(a, b) { if (!b || a.length !== b.length) return false; for (var i = 0; i < a.length; i++) if (a[i] !== b[i]) return false; return true; }

function threeNotes(THREE, renderer, objects) {
  var props = renderer.properties;
  var epoch = 1;                               // rises with anything draws depend on that is not compared one by one
  ['addAttribute', 'setAttribute', 'removeAttribute', 'deleteAttribute', 'setIndex', 'addGroup', 'clearGroups'].forEach(function (k) {
    threeHook(THREE.BufferGeometry.prototype, k, function () { epoch++; });
  });
  ['setSize', 'setPixelRatio', 'setViewport', 'setScissor', 'setScissorTest', 'setClearColor', 'setClearAlpha', 'setDrawingBufferSize',
    'setRenderTarget', 'setFramebuffer', 'forceContextRestore'].forEach(function (k) { threeHook(renderer, k, function () { epoch++; }); });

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
    this.known = threeKnows(m);
    this.r = m.color.r; this.g = m.color.g; this.b = m.color.b;
    this.e = m.emissive || null; this.er = this.e ? m.emissive.r : 0; this.eg = this.e ? m.emissive.g : 0; this.eb = this.e ? m.emissive.b : 0;
    this.tex = MAPS.filter(function (k) { return m[k]; }).map(function (k) { return new TexNote(m[k]); });
    this.checked = -1; this.good = false;
  }
  function sameMaterial(n) {
    if (n.checked === objects.now) return n.good;
    n.checked = objects.now;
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
    if (n.checked === objects.now) return n.good;
    n.checked = objects.now;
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
  function frame(scene) {
    var f = scene.fog, b = scene.background, c = renderer.domElement;
    return [epoch, b, b.r, b.g, b.b, f, f ? f.color.r : 0, f ? f.color.g : 0, f ? f.color.b : 0, f ? f.near : 0, f ? f.far : 0, f ? f.density : 0,
      c.width, c.height, renderer.toneMapping, renderer.toneMappingExposure, renderer.toneMappingWhitePoint, renderer.gammaFactor,
      renderer.gammaInput, renderer.gammaOutput, renderer.physicallyCorrectLights, renderer.autoClearColor, renderer.autoClearDepth,
      renderer.autoClearStencil];
  }
  function good(r) {
    var k = r.kept, o = r.o;
    return k !== null && k.epoch === epoch && k.mat.m === o.material && k.geo.g === o.geometry && k.shadow === o.receiveShadow &&
      k.mode === o.drawMode && (!r.skin || k.skeleton === o.skeleton) && k.mirrored === mirrored(r) && sameMaterial(k.mat) && sameGeometry(k.geo);
  }
  return {
    keep: function (id, r) { return new Kept(id, r); },   // a draw of an object, as it is now
    good: good,                                // the object's kept draw is what it would be made as now
    frame: frame                               // what all draws of a frame have in common, as a list
  };
}
