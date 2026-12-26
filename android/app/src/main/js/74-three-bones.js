// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: bones
// One matrix texture per set of bones (Skeleton.update in the page, dya-offline-three-perf), computed and given to GL
// only when a bone moved. uploads: those of this frame, which glReplay takes.
function threeBones(props, objects) {
  var uploads = [], bonesOf = new Map();
  function Bones(g) {
    this.g = g; this.recs = null; this.graph = 0; this.done = 0; this.checked = -1;
    this.source = H.glTextureSource(props.get(g.tex).__webglTexture, g.arr, g.size, g.size);
  }
  // False: something is as three.js alone knows it.
  function update(skeletons) {
    var now = objects.now, graph = objects.graph, recOf = objects.recOf;
    uploads.length = 0;
    for (var i = 0; i < skeletons.length; i++) {
      var s = skeletons[i], g = s.__dyaG;
      if (!g || s.boneTexture !== g.tex || props.get(g.tex).__webglTexture === undefined) return false;
      var b = bonesOf.get(g);
      if (!b) { b = new Bones(g); if (b.source === undefined) return false; bonesOf.set(g, b); }
      if (b.checked === now) continue;
      b.checked = now;
      if (b.graph !== graph) { b.recs = g.bones.map(function (x) { return x ? recOf.get(x) : null; }); b.graph = graph; b.done = 0; }
      var moved = b.done === 0;
      for (var k = 0; !moved && k < b.recs.length; k++) moved = !b.recs[k] || b.recs[k].stamp > b.done;
      b.done = now;
      if (!moved) continue;
      s.update();
      var p = props.get(g.tex);
      if (p.__version !== g.tex.version) { uploads.push(b.source); p.__version = g.tex.version; }
    }
    return true;
  }

  function undo() {                            // three.js uploads them
    bonesOf.forEach(function (b) { if (uploads.indexOf(b.source) >= 0) props.get(b.g.tex).__version = -1; });
  }
  return { uploads: uploads, update: update, undo: undo };
}
