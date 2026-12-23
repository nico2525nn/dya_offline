// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: animation tracks together
// A player's action has some 70 tracks, and AnimationAction._update has each of them search the same key
// times and interpolate for itself. Most tracks (sizes, distances between bones) have one value in all their
// keys. Here an action finds its place among the key times once, and tracks with one value just give it (three.js
// gives them v * (1 - a) + v * a, which is v but for the last bit of a double). The rest is computed as before,
// except that a bone's Euler angles, which three.js renews with every change of its quaternion and nobody
// reads, are computed when somebody does.
function installMixer(THREE) {
  if (!THREE || THREE.REVISION !== '109') return;
  var MP = THREE.AnimationMixer.prototype, clipAction = MP.clipAction;
  var Any = THREE.Interpolant.prototype, Linear = THREE.LinearInterpolant.prototype, Quat = THREE.QuaternionLinearInterpolant.prototype;
  var OTHER = 0, ONE = 1, LINEAR = 2, QUATERNION = 3;
  function sameItems(a, b) {
    if (a.length !== b.length) return false;
    for (var i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
  }
  function kindOf(it) {
    if (it.evaluate !== Any.evaluate || it.beforeStart_ !== Any.copySampleValue_ || it.afterEnd_ !== Any.copySampleValue_ ||
        it.intervalChanged_ !== Any.intervalChanged_ || it.parameterPositions.length === 0) return OTHER;
    var linear = it.interpolate_ === Linear.interpolate_;
    if (!linear && !(it.interpolate_ === Quat.interpolate_ && it.valueSize === 4)) return OTHER;
    var s = it.sampleValues, n = it.valueSize;
    for (var i = n; i < s.length; i++) if (!Object.is(s[i], s[i - n])) return linear ? LINEAR : QUATERNION;
    return ONE;
  }
  // object.rotation of an object whose quaternion is animated
  function settle(e) { e.__stale = false; e.setFromQuaternion(e.__quaternion, undefined, false); }
  var lazy = {};
  ['_x', '_y', '_z', '_order'].forEach(function (k) {
    var own = '_' + k;
    lazy[k] = {
      configurable: true, enumerable: true,
      get: function () { if (this.__stale) settle(this); return this[own]; },
      set: function (v) { if (this.__stale) settle(this); this[own] = v; }
    };
  });
  function lazyAngles(o) {
    var e = o.rotation, q = o.quaternion;
    if (e.__quaternion !== undefined || !e.isEuler) return;
    var was = { __stale: false, __quaternion: q };
    for (var k in lazy) was['_' + k] = e[k];
    for (k in was) Object.defineProperty(e, k, { value: was[k], writable: true, enumerable: false, configurable: true });
    Object.defineProperties(e, lazy);
    q._onChange(function () { e.__stale = true; });
  }
  function Plan(tracks, mixers) {
    mixers.forEach(function (m) {
      var b = m.binding, o = b && b.node;
      if (o && o.isObject3D && b.resolvedProperty === o.quaternion) lazyAngles(o);
    });
    var times = this.times = [];               // the different lists of key times
    this.tracks = tracks;
    this.at = []; this.part = [];              // by list: the first key after the time, how far on the way to it
    this.kind = tracks.map(kindOf);
    this.list = tracks.map(function (it, i) {
      if (this.kind[i] < LINEAR) return -1;
      for (var k = 0; k < times.length; k++) if (sameItems(times[k], it.parameterPositions)) return k;
      this.at.push(0); this.part.push(0);
      return times.push(it.parameterPositions) - 1;
    }, this);
    this.samples = tracks.map(function (it) { return it.sampleValues; });
  }
  Plan.prototype.seek = function (time) {
    for (var k = 0; k < this.times.length; k++) {
      var t = this.times[k], n = t.length, i = this.at[k];
      while (i < n && time >= t[i]) i++;
      while (i > 0 && time < t[i - 1]) i--;
      this.at[k] = i;
      this.part[k] = i > 0 && i < n ? (time - t[i - 1]) / (t[i] - t[i - 1]) : 0;
    }
  };
  function evaluate(action, time, accu, weight) {
    var tracks = action._interpolants, mixers = action._propertyBindings, plan = action.__dyaPlan, i, j;
    if (plan === undefined || plan.tracks !== tracks) plan = action.__dyaPlan = new Plan(tracks, mixers);
    plan.seek(time);
    for (i = 0; i < tracks.length; i++) {
      var kind = plan.kind[i], mixer = mixers[i], b = mixer.buffer, size = mixer.valueSize;
      if (kind === OTHER || tracks[i].resultBuffer !== b) { tracks[i].evaluate(time); mixer.accumulate(accu, weight); continue; }
      var s = plan.samples[i], to = accu * size + size, first = mixer.cumulativeWeight === 0;
      if (kind === ONE) for (j = 0; j < size; j++) b[j] = s[j];
      else {
        var k = plan.list[i], at = plan.at[k], part = plan.part[k], n = plan.times[k].length;
        if (at === 0 || at === n) { var from = at === 0 ? 0 : (n - 1) * size; for (j = 0; j < size; j++) b[j] = s[from + j]; }
        else if (kind === LINEAR) {
          var o1 = at * size, o0 = o1 - size, rest = 1 - part;
          for (j = 0; j < size; j++) b[j] = s[o0 + j] * rest + s[o1 + j] * part;
        } else THREE.Quaternion.slerpFlat(b, 0, s, at * 4 - 4, s, at * 4, part);
      }
      if (first) { for (j = 0; j < size; j++) b[to + j] = b[j]; mixer.cumulativeWeight = weight; }
      else mixer.accumulate(accu, weight);
    }
  }
  function patch(proto) {
    var stock = proto._update;
    proto._update = function (time, delta, direction, accu) {
      // disabled, not begun yet: nothing to win
      if (!this.enabled || this._startTime !== null) return stock.apply(this, arguments);
      var t = this._updateTime(delta * this._updateTimeScale(time)), weight = this._updateWeight(time);
      if (!(weight > 0)) return;
      if (t === t) { evaluate(this, t, accu, weight); return; }
      for (var i = 0; i < this._interpolants.length; i++) { this._interpolants[i].evaluate(t); this._propertyBindings[i].accumulate(accu, weight); }
    };
  }
  MP.clipAction = function () {                // the class is not exported: found at the first action
    var a = clipAction.apply(this, arguments);
    if (a) { patch(Object.getPrototypeOf(a)); MP.clipAction = clipAction; }
    return a;
  };
}
