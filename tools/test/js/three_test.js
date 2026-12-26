// SPDX-License-Identifier: GPL-3.0-or-later
// node three_test.js THREE.MIN.JS: js/74-three*.js against three.js alone, without a GPU. Random scenes move, grow and
// change, players with animated bones walk in and out of the picture. In every frame the objects drawn and their order have
// to be three.js's, and so has what is given to GL for them, to the last bit: matrices, the camera, bones. A kept draw
// is only used again while nothing it was made from has changed.
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm'), assert = require('assert');
const JS = path.join(__dirname, '../../../android/app/src/main/js');
const SPEC = JSON.parse(fs.readFileSync(path.join(JS, '../assets/setup/patches.json'), 'utf8'));
// what the patched page does for three.js: one matrix texture per set of bones
const PAGE = /<script id="dya-offline-three-perf">([^]*?)<\/script>/.exec(SPEC.files['m.html'].map((p) => p.to).join('\n'))[1];
const PARTS = fs.readdirSync(JS).filter((f) => /^7[34]-/.test(f)).sort().map((f) => fs.readFileSync(path.join(JS, f), 'utf8')).join('\n');

// A GL that says yes to everything, and keeps the float textures it is given (bones).
function fakeGL() {
  let bound = null;
  const answers = {
    bindTexture: (target, texture) => { bound = texture; },
    texImage2D: (...a) => { if (a.length === 9 && ArrayBuffer.isView(a[8]) && a[8].BYTES_PER_ELEMENT === 4) bound.floats = a[8].slice(); },
    getExtension: (name) => (name === 'OES_texture_float' ? {} : null), getContextAttributes: () => ({ alpha: false, antialias: true }), isContextLost: () => false,
    getShaderPrecisionFormat: () => ({ precision: 23, rangeMin: 127, rangeMax: 127 }), getShaderInfoLog: () => '', getProgramInfoLog: () => '',
    getParameter: (p) => (p === 7938 ? 'WebGL 1.0' : p === 35724 ? 'WebGL GLSL ES 1.0' : p === 3088 || p === 2978 ? [0, 0, 300, 150] : 4096),
    getShaderParameter: () => true, getProgramParameter: (p, what) => (what === 35718 ? 1 : what === 35721 ? 0 : true), getError: () => 0,
    checkFramebufferStatus: () => 36053, getActiveUniform: () => ({ name: 'boneTexture', type: 35678, size: 1 }), getActiveAttrib: () => null, getAttribLocation: () => 0, getUniformLocation: () => ({})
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
  const native = { ids: null, replayed: null, kept: new Set(), next: 1, logs: [], sources: [] };
  c.H = {
    log: (level, text) => native.logs.push(text), glReplayArgs: (ids, frame, floats) => { Object.assign(native, { ids, frame, floats }); }, glIsClear: () => true,
    glTextureSource: (texture, from) => native.sources.push({ texture, from }) - 1,
    glForget: (id) => { assert(native.kept.delete(id), 'a draw is forgotten that is not kept'); },
    glCapture: (on) => {
      if (on) return undefined;
      const lists = c.renderer.renderLists.get(c.scene, c.camera), n = lists.opaque.length + lists.transparent.length + 1, out = [];
      for (let i = 0; i < n; i++) { native.kept.add(native.next); out.push(native.next++); }
      return out;
    },
    glReplay: (gl, n, ...uploads) => { uploads.forEach((s) => { native.sources[s].texture.floats = native.sources[s].from.slice(); }); native.replayed = Array.from(native.ids.slice(0, n)); native.replayed.forEach((id) => assert(native.kept.has(id))); return true; }
  };
  vm.createContext(c);
  vm.runInContext(fs.readFileSync(process.argv[2], 'utf8'), c);
  if (patched) vm.runInContext(PARTS + '\ninstallMixer(THREE); installThree(THREE);\n' + PAGE, c);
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
  // three players: bones, two parts of the body over the same ones, and something in a hand
  const players = [0, 1, 2].map((p) => {
    const root = new T.Object3D(), bones = [0, 1, 2, 3].map((i) => { const b = new T.Bone(); b.name = 'b' + i; b.position.y = i ? 1 : 0; return b; });
    bones.reduce((a, b) => (a.add(b), b)); root.add(bones[0]);
    const skin = new T.MeshStandardMaterial({ color: 0x404040 + p, skinning: true });
    root.position.set(p * 6 - 6, 0, 0); scene.add(root); root.updateMatrixWorld(true);
    const parts = [0, 1].map(() => { const m = new T.SkinnedMesh(geometries[0], skin); root.add(m); m.bind(new T.Skeleton(bones), m.matrixWorld); return m; });
    const hand = new T.Mesh(geometries[1], materials[0]); bones[3].add(hand);
    const times = [0, 0.4, 1], turn = (a) => new T.Quaternion().setFromEuler(new T.Euler(a, a / 2, 0)).toArray();
    const mixer = new T.AnimationMixer(root), clip = new T.AnimationClip('c', -1, bones.flatMap((b, i) => [
      new T.QuaternionKeyframeTrack(b.name + '.quaternion', times, [...turn(0), ...turn(i + p + 0.5), ...turn(0)]),
      new T.VectorKeyframeTrack(b.name + '.position', times, [0, i ? 1 : 0, 0, p, i, 1, 0, i ? 1 : 0, 0])]));
    mixer.clipAction(clip).play();
    return { root, parts, hand, mixer, moves: true };
  });
  const byId = new Map();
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
    else if (x < 0.67) { const q = things[1 + ((r() * 3) | 0)]; q.matrixAutoUpdate = !q.matrixAutoUpdate; if (!q.matrixAutoUpdate) q.matrix.makeTranslation(r(), r(), 0); }
    else if (x < 0.68) { if (!o.matrixAutoUpdate) o.matrix.elements[12] += 1; }
    else if (x < 0.69) { const g = geometries[0].attributes.position; g.needsUpdate = true; }
    else if (x < 0.7) { renderer.setClearColor(0x102030); all = true; }
    else if (x < 0.76) { const p = any(players); p.root.position.x = r() < 0.4 ? 400 : r() < 0.5 ? r() * 16 - 8 : 27 + r() * 4; }
    else if (x < 0.79) { const p = any(players); p.moves = !p.moves; }
    players.forEach((p) => { if (p.moves) p.mixer.update(1 / 60); });
    c.native.replayed = null;
    const looks = new Map(materials.map((q) => [q, JSON.stringify([q.opacity, q.side, q.transparent, q.alphaTest, q.depthWrite, q.color.r])]));
    renderer.render(scene, camera);
    things.concat(...players.map((p) => [...p.parts, p.hand])).forEach((q) => byId.set(q.id, q));
    const lists = renderer.renderLists.get(scene, camera);
    // (whoever goes through the scene has all players' matrices computed: not in every frame)
    const matrices = [];
    if (f % 5 === 0) scene.traverse((q) => matrices.push(...q.matrixWorld.elements));
    yield { matrices, drawn: Array.from(lists.opaque.concat(lists.transparent), (i) => i.object.id), looks, all, byId, camera, players };
  }
}

const version = (g) => (g.isGeometry ? g._bufferGeometry : g).attributes.position.version;
const look = (o, looks) => [o.material.id, looks.get(o.material), o.matrixWorld.determinant() < 0, version(o.geometry)].join();
// (the lists are of different pages, which deepStrictEqual minds)
function same(a, b, what) {
  assert.strictEqual(a.length, b.length, what);
  for (let i = 0; i < a.length; i++) if (!Object.is(a[i], b[i])) assert.fail(`${what}: ${a[i]} instead of ${b[i]} at ${i}`);
}
// What GL is given for an object, as kDynamic in gl_replay.cc has it.
const given = (o) => Float32Array.from([...o.modelViewMatrix.elements, ...o.normalMatrix.elements, ...o.matrixWorld.elements, ...(o.isSkinnedMesh ? o.bindMatrixInverse.elements : [])]);
const bonesOf = (c, o) => c.renderer.properties.get(o.skeleton.boneTexture).__webglTexture.floats.slice(0, 16 * o.skeleton.bones.length);
let frames = 0, repeated = 0, values = 0, skinned = 0, away = 0;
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
      const cam = x.value.camera;
      same(two.native.frame.slice(), Float32Array.from([...cam.matrixWorldInverse.elements, ...cam.projectionMatrix.elements, ...cam.position.toArray()]), `camera, seed ${seed}`);
      assert.strictEqual(list.length - 1, x.value.drawn.length, `number of draws, seed ${seed}`);
      x.value.drawn.forEach((id, i) => {
        const made = madeOf.get(list[i + 1]), o = y.value.byId.get(id + base), stock = x.value.byId.get(id), want = given(stock);
        assert.strictEqual(made.id, id + base, `order, seed ${seed}`);
        assert.strictEqual(made.look, look(o, y.value.looks), `an outdated draw, seed ${seed}`);
        same(two.native.floats.slice(57 * (i + 1), 57 * (i + 1) + want.length), want, `matrices for GL, seed ${seed}`);
        values += want.length;
      });
    } else {
      const lists = two.renderer.renderLists.get(two.scene, two.camera), items = lists.opaque.concat(lists.transparent);
      assert.deepStrictEqual(Array.from(items, (i) => i.object.id - base), x.value.drawn, `order, seed ${seed}`);
      items.forEach((it, i) => madeOf.set(two.native.next - items.length + i, { id: it.object.id, look: look(it.object, y.value.looks) }));
    }
    x.value.drawn.forEach((id) => {
      const o = y.value.byId.get(id + two.scene.id - one.scene.id);
      if (!o.isSkinnedMesh) return;
      skinned++;
      same(bonesOf(two, o), bonesOf(one, x.value.byId.get(id)), `bones in GL, seed ${seed}`);
    });
    away += y.value.players.filter((p) => p.root.__dyaPlayer.unseen).length;
  }
  assert.deepStrictEqual(two.native.logs, []);
}
assert(skinned > frames && away > frames / 4, `players in ${skinned} draws, ${away} times put off`);
assert(repeated > frames / 3, `only ${repeated} of ${frames} frames were repeated`);
console.log(`ok   three.js: ${frames} frames, ${repeated} of them from kept draws, ${skinned} of players, ${values} values for GL the same to the last bit`);
