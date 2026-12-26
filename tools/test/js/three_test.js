// SPDX-License-Identifier: GPL-3.0-or-later
// node three_test.js THREE.MIN.JS: js/74-three*.js against three.js alone, without a GPU. Random scenes move, grow and
// change; every frame the world matrices have to be three.js's to the last bit, the objects drawn and their order
// too, and a kept draw is only used again while nothing it was made from has changed.
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm'), assert = require('assert');
const JS = path.join(__dirname, '../../../android/app/src/main/js');
const PARTS = fs.readdirSync(JS).filter((f) => /^7[34]-/.test(f)).sort().map((f) => fs.readFileSync(path.join(JS, f), 'utf8')).join('\n');

// A GL that says yes to everything.
function fakeGL() {
  const answers = {
    getExtension: () => null, getContextAttributes: () => ({ alpha: false, antialias: true }), isContextLost: () => false,
    getShaderPrecisionFormat: () => ({ precision: 23, rangeMin: 127, rangeMax: 127 }), getShaderInfoLog: () => '', getProgramInfoLog: () => '',
    getParameter: (p) => (p === 7938 ? 'WebGL 1.0' : p === 35724 ? 'WebGL GLSL ES 1.0' : p === 3088 || p === 2978 ? [0, 0, 300, 150] : 4096),
    getShaderParameter: () => true, getProgramParameter: (p, what) => (what === 35718 || what === 35721 ? 0 : true), getError: () => 0,
    checkFramebufferStatus: () => 36053, getActiveUniform: () => null, getActiveAttrib: () => null, getAttribLocation: () => 0, getUniformLocation: () => null
  };
  let made = 0;
  return new Proxy({}, { get(t, k) {
    if (k in t) return t[k];
    if (typeof k !== 'string') return undefined;
    if (k === k.toUpperCase()) return t[k] = ({ VERSION: 7938, SHADING_LANGUAGE_VERSION: 35724, SCISSOR_BOX: 3088, VIEWPORT: 2978, ACTIVE_UNIFORMS: 35718,
      ACTIVE_ATTRIBUTES: 35721 })[k] || 50000 + ++made;
    return t[k] = answers[k] || (k.startsWith('create') ? () => ({ n: ++made }) : () => undefined);
  } });
}

function page(patched) {
  const canvas = { width: 300, height: 150, style: {}, addEventListener() {}, removeEventListener() {} };
  canvas.getContext = () => canvas.gl || (canvas.gl = fakeGL());
  const c = { console: { warn() {}, log() {}, error: console.error }, HTMLImageElement: class {}, BOOT: { debug: true }, document: { createElementNS: () => canvas, createElement: () => canvas } };
  c.self = c.window = c.G = c;
  // The native side: a draw is a number, and what was drawn is written down.
  let captured = null;
  const native = { ids: null, replayed: null, kept: new Set(), next: 1, logs: [] };
  c.H = {
    log: (level, text) => native.logs.push(text), glReplayArgs: (ids) => { native.ids = ids; }, glIsClear: () => true, glTextureSource: () => 1,
    glForget: (id) => { assert(native.kept.delete(id), 'a draw is forgotten that is not kept'); },
    glCapture: (on) => {
      if (on) { captured = true; return undefined; }
      captured = null;
      const lists = c.renderer.renderLists.get(c.scene, c.camera), n = lists.opaque.length + lists.transparent.length + 1, out = [];
      for (let i = 0; i < n; i++) { native.kept.add(native.next); out.push(native.next++); }
      return out;
    },
    glReplay: (gl, n) => { native.replayed = Array.from(native.ids.slice(0, n)); native.replayed.forEach((id) => assert(native.kept.has(id))); return true; }
  };
  vm.createContext(c);
  vm.runInContext(fs.readFileSync(process.argv[2], 'utf8'), c);
  if (patched) vm.runInContext(PARTS + '\ninstallThree(THREE);', c);
  c.native = native;
  return c;
}
function random(seed) { return () => (seed = (seed * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff; }

const CHANGES = [['opacity', (r) => r()], ['side', (r) => (r() * 3) | 0], ['transparent', (r) => r() < 0.5], ['alphaTest', (r) => (r() < 0.5 ? 0 : 0.5)],
  ['depthWrite', (r) => r() < 0.5], ['visible', (r) => r() < 0.8], ['color', (r) => r()]];

// The same things happen to the scene of each page; every frame says what was seen of it.
function* play(c, seed) {
  const T = c.THREE, r = random(seed), any = (list) => list[(r() * list.length) | 0];
  const renderer = c.renderer = new T.WebGLRenderer({}), scene = c.scene = new T.Scene(), camera = c.camera = new T.PerspectiveCamera(50, 2, 0.1, 200);
  scene.background = new T.Color(0x203040); scene.add(new T.AmbientLight(0xffffff, 1));
  camera.position.set(0, 2, 30);
  const geometries = [new T.BoxBufferGeometry(1, 2, 1), new T.PlaneBufferGeometry(3, 3), new T.BoxGeometry(1, 1, 1)], things = [scene], meshes = [];
  const materials = [0, 1, 2, 3].map((i) => new (i % 2 ? T.MeshBasicMaterial : T.MeshStandardMaterial)({ color: 0x808080, transparent: i > 1 }));
  function grow() {
    const o = r() < 0.7 ? new T.Mesh(any(geometries), any(materials)) : r() < 0.5 ? new T.Group() : new T.Object3D();
    if (o.isMesh) meshes.push(o);
    o.position.set(r() * 20 - 10, r() * 10 - 5, r() * 20 - 10);
    if (r() < 0.2) o.renderOrder = (r() * 3) | 0;
    if (r() < 0.1) o.scale.x = -1;
    any(things).add(o); things.push(o);
  }
  for (let i = 0; i < 40; i++) grow();
  for (let f = 0; f < 300; f++) {
    let all = false;                           // every draw has to be made again
    const x = r(), o = things[1 + ((r() * (things.length - 1)) | 0)], m = any(materials);
    if (x < 0.3) o.position.x += r() - 0.5;
    else if (x < 0.4) o.rotation.y = r() * 6;
    else if (x < 0.43) o.scale.z = 0.5 + r();
    else if (x < 0.45) o.scale.x = -o.scale.x;
    else if (x < 0.5) o.visible = !o.visible;
    else if (x < 0.55) { camera.position.x = r() * 8 - 4; camera.rotation.y = r() * 0.4 - 0.2; }
    else if (x < 0.6) {
      const [k, value] = any(CHANGES), v = value(r);
      if (k === 'color') m.color.r = v; else m[k] = v;
    } else if (x < 0.62) grow();
    else if (x < 0.63) { if (o.parent) o.parent.remove(o); }
    else if (x < 0.65) o.updateMatrixWorld(true);
    else if (x < 0.66) { const mesh = any(meshes); mesh.material = m; }
    else if (x < 0.67) { o.matrixAutoUpdate = !o.matrixAutoUpdate; if (!o.matrixAutoUpdate) o.matrix.makeTranslation(r(), r(), 0); }
    else if (x < 0.68) { if (!o.matrixAutoUpdate) o.matrix.elements[12] += 1; }
    else if (x < 0.69) { const g = geometries[0].attributes.position; g.needsUpdate = true; }
    else if (x < 0.7) { renderer.setClearColor(0x102030); all = true; }
    c.native.replayed = null;
    const looks = new Map(materials.map((q) => [q, JSON.stringify([q.opacity, q.side, q.transparent, q.alphaTest, q.depthWrite, q.color.r])]));
    renderer.render(scene, camera);
    const seen = [], lists = renderer.renderLists.get(scene, camera);
    scene.traverse((q) => seen.push(...q.matrixWorld.elements));
    yield { matrices: seen, drawn: Array.from(lists.opaque.concat(lists.transparent), (i) => i.object.id), looks, all };
  }
}

const look = (o, looks) => [o.material.id, looks.get(o.material), o.matrixWorld.determinant() < 0].join();
let frames = 0, repeated = 0, values = 0;
for (let seed = 1; seed <= 12; seed++) {
  const one = page(false), two = page(true), a = play(one, seed), b = play(two, seed), madeOf = new Map();
  for (;;) {
    const x = a.next(), y = b.next();
    if (x.done) break;
    frames++;
    assert.deepStrictEqual(y.value.matrices, x.value.matrices, `matrices, seed ${seed}`);
    values += x.value.matrices.length;
    const base = two.scene.id - one.scene.id, list = two.native.replayed;
    if (list) {
      assert(!y.value.all, `an outdated frame, seed ${seed}`);
      repeated++;
      // each kept draw is of the object three.js draws there, and that looks as it did when the draw was made
      assert.strictEqual(list.length - 1, x.value.drawn.length, `number of draws, seed ${seed}`);
      x.value.drawn.forEach((id, i) => {
        const made = madeOf.get(list[i + 1]), o = two.scene.getObjectById(id + base);
        assert.strictEqual(made.id, id + base, `order, seed ${seed}`);
        assert.strictEqual(made.look, look(o, y.value.looks), `an outdated draw, seed ${seed}`);
      });
    } else {
      const lists = two.renderer.renderLists.get(two.scene, two.camera), items = lists.opaque.concat(lists.transparent);
      assert.deepStrictEqual(Array.from(items, (i) => i.object.id - base), x.value.drawn, `order, seed ${seed}`);
      items.forEach((it, i) => madeOf.set(two.native.next - items.length + i, { id: it.object.id, look: look(it.object, y.value.looks) }));
    }
  }
  assert.deepStrictEqual(two.native.logs, []);
}
assert(repeated > frames / 3, `only ${repeated} of ${frames} frames were repeated`);
console.log(`ok   three.js: ${frames} frames, ${repeated} of them from kept draws, ${values} matrix values the same to the last bit`);
