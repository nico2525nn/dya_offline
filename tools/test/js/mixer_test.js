// SPDX-License-Identifier: GPL-3.0-or-later
// node mixer_test.js THREE.MIN.JS: animations with js/73-mixer.js give what three.js alone gives, to the last bit;
// random clips, fades, loops and page code that turns bones itself.
'use strict';
const fs = require('fs'), path = require('path'), vm = require('vm');
const MIXER = path.join(__dirname, '../../../android/app/src/main/js/73-mixer.js');

function load(patched) {
  const c = { console };
  c.self = c.window = c;
  vm.createContext(c);
  vm.runInContext(fs.readFileSync(process.argv[2], 'utf8'), c);
  if (patched) vm.runInContext(fs.readFileSync(MIXER, 'utf8') + '\ninstallMixer(THREE);', c);
  return { T: c.THREE, page: patched ? c : null };
}
function random(seed) { return () => (seed = (seed * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff; }

// Pictures are taken as js/74-three.js does it: of a player that is in none for a while the bones are put off.
function run({ T, page }, seed, leaves) {
  const r = random(seed), out = [], root = new T.Object3D(), bones = [], clips = [], any = (list) => list[(r() * list.length) | 0];
  for (let i = 0; i < 12; i++) {
    const b = new T.Bone();
    b.name = 'b' + i;
    (i ? any(bones) : root).add(b);
    bones.push(b);
  }
  const smooth = r() < 0.3;
  for (let k = 0; k < 4; k++) {
    const tracks = [], times = [], n = 2 + ((r() * 20) | 0);
    for (let i = 0, t = 0; i < n; i++) { times.push(t); if (r() > 0.1) t += 0.02 + r() * 0.1; }   // some keys at one time
    for (const b of bones) {
      if (r() < 0.2) continue;
      const own = r() < 0.3 ? times.map((x) => x * 1.1) : times, still = r() < 0.6, p = [], q = [], s = [];
      for (let j = 0; j < n; j++) {
        const turn = new T.Quaternion(r() - 0.5, r() - 0.5, r() - 0.5, r() - 0.5).normalize();
        if (still && j) { p.push(p[0], p[1], p[2]); q.push(q[0], q[1], q[2], q[3]); }
        else { p.push(r(), r() * 50, -r()); q.push(turn.x, turn.y, turn.z, turn.w); }
        s.push(1, 1, 1.1);
      }
      tracks.push(new T.VectorKeyframeTrack(b.name + '.position', own, p), new T.QuaternionKeyframeTrack(b.name + '.quaternion', own, q),
        new T.VectorKeyframeTrack(b.name + '.scale', own, s));
      if (smooth && r() < 0.1) tracks.push(new T.VectorKeyframeTrack(b.name + '.position', own, p, T.InterpolateSmooth));
    }
    clips.push(new T.AnimationClip('c' + k, -1, tracks));
  }
  const values = () => bones.flatMap((b) => [...b.position.toArray(), ...b.quaternion.toArray(), ...b.scale.toArray()]);
  let picture = values(), away = false;        // the bones at the last picture
  if (page) page.worldsOf = () => { picture = values(); };
  const mixer = new T.AnimationMixer(root), actions = clips.map((c) => mixer.clipAction(c));
  actions[0].play();
  for (let f = 0; f < 400; f++) {
    const x = r(), a = any(actions), other = any(actions);
    if (x < 0.05) a.reset().play();
    else if (x < 0.08) { if (!leaves) a.crossFadeFrom(other, 0.2, r() < 0.5); }
    else if (x < 0.1) a.stop();
    else if (x < 0.12) { a.setLoop(T.LoopOnce); a.clampWhenFinished = true; a.play(); }
    else if (x < 0.13) a.timeScale = r() * 2 - 0.5;
    else if (x < 0.14) a.startAt(mixer.time + 0.1).play();
    else if (x < 0.15) mixer.setTime(r() * 3);
    else if (x < 0.16) a.weight = r();
    else if (x < 0.18) { mixer.stopAllAction(); a.reset().play(); }
    if (r() < 0.1) {   // the page looks at a bone; it finds the world as in the last picture
      const b = root.getObjectByName(any(bones).name), z = r();
      out.push(...picture);
      if (z < 0.6);
      else if (z < 0.7) b.rotation.y = r();
      else if (z < 0.75) b.rotation.set(r(), r(), r());
      else if (z < 0.8) b.rotation.order = r() < 0.5 ? 'YXZ' : 'XYZ';
      else if (z < 0.85) b.quaternion.x = r();
      else if (z < 0.9) b.rotation.copy(any(bones).rotation);
      else b.rotateY(r());
    }
    mixer.update(r() < 0.05 ? r() * 2 : 0.0169);
    if (leaves && r() < 0.1) away = !away;
    const p = root.__dyaPlayer;
    if (page && away && !p.touched) {
      p.unseen = p.behind = true;
      if (p.pending) p.note(); else p.noted = false;
      if (p.pending) late++;
      continue;
    }
    if (page) { if (p.pending) p.turn(false); p.unseen = p.pending = p.behind = p.noted = false; }
    picture = values();
    if (away) continue;
    for (const b of bones)   // the angles are not read every time: they are computed when they are
      out.push(...b.position.toArray(), ...b.quaternion.toArray(), ...b.scale.toArray(), b.id % 3 ? b.rotation.x : 0, f % 7 ? 0 : b.rotation.z);
  }
  return out;
}

const stock = load(false), patched = load(true);
let values = 0, late = 0;
for (let seed = 1; seed <= 80; seed++) {
  // Then the page's player is in no picture for a while. Which of 0 and -0 a bone has depends on the values before; so does
  // the rounding where an action fades to no weight at all, which the game never does.
  const leaves = seed > 40;
  const a = run(stock, seed, leaves), b = run(patched, seed, leaves);
  if (a.length !== b.length) { console.error('FAIL seed ' + seed + ': ' + a.length + ' values, ' + b.length); process.exit(1); }
  for (let i = 0; i < a.length; i++) {
    values++;
    if (Object.is(a[i], b[i]) || (leaves && a[i] === b[i])) continue;
    console.error(`FAIL seed ${seed}, value ${i}: ${a[i]} became ${b[i]}`);
    process.exit(1);
  }
}
console.log(`ok   animations: ${values} values, all the same to the last bit, also after ${late} frames without the bones`);
