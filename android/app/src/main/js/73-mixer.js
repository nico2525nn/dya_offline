// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ three.js: animation tracks together
// A player's action has some 70 tracks, and AnimationAction._update has each of them search the same key
// times and interpolate for itself. Here an action finds its place among the key times once, and a turn that is
// the same in all keys is just given. Every value is the same as three.js's to the last bit: a size that never
// changes is computed as v * (1 - a) + v * a all the same, because that is not always v. A bone's Euler angles,
// which three.js renews with every change of its quaternion and nobody reads, are computed when somebody does.
//
// At bat three of the thirteen players are in the picture. The others' actions go on (time, weight, end), but
// their bones are only turned when the player comes into the picture or the page looks at one of them, which it
// does through getObjectByName. The bones then are what they would have been, and so are the world matrices: those
// of the last frame that was rendered (74-three-objects.js).
var laterPlayers = true;   // false: not this version of the game (editScript)

// An animated object and its mixer.
function Player(mixer) {
  this.mixer = mixer; this.root = mixer._root;
  this.unseen = false;                         // not in the last picture
  this.pending = false;                        // actions went on without the bones
  this.behind = false;                         // the world matrices of its parts are not those of the last picture
  this.noted = false; this.notes = [];         // what the actions were at the last picture, if the bones are not
  this.touched = false;                        // the page turned a bone: three.js lets that be as long as the action's value stays
  this.reach = -1; this.limits = null; this.first = 0; this.end = 0;   // 74-three-objects.js
}
var players = [];                              // of the scene (74-three-objects.js)
var playersMade = 0, worldsOf = null;
function playerOf(o) { for (; o; o = o.parent) if (o.__dyaPlayer !== undefined) return o.__dyaPlayer; return null; }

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
    if (linear) return LINEAR;
    for (var i = n; i < s.length; i++) if (!Object.is(s[i], s[i - n])) return QUATERNION;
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
    this.simple = this.kind.indexOf(OTHER) < 0;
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
  function pose(action, time, weight, accu) {
    if (!(weight > 0)) return;
    if (time === time) { evaluate(action, time, accu, weight); return; }
    for (var i = 0; i < action._interpolants.length; i++) { action._interpolants[i].evaluate(time); action._propertyBindings[i].accumulate(accu, weight); }
  }
  // The bones as the actions are now, or were at the last picture.
  Player.prototype.turn = function (noted) {
    var m = this.mixer, accu = m._accuIndex ^= 1, i;
    if (noted) for (i = 0; i < this.notes.length; i++) pose(this.notes[i].action, this.notes[i].time, this.notes[i].weight, accu);
    else for (i = 0; i < m._nActiveActions; i++) pose(m._actions[i], m._actions[i].__time, m._actions[i].__weight, accu);
    for (i = 0; i < m._nActiveBindings; i++) m._bindings[i].apply(accu);
  };
  Player.prototype.note = function () {
    var m = this.mixer, n = m._nActiveActions;
    this.noted = true; this.notes.length = n;
    for (var i = 0; i < n; i++) {
      var a = m._actions[i], s = this.notes[i] || (this.notes[i] = { action: null, time: 0, weight: 0 });
      s.action = a; s.time = a.__time; s.weight = a.__weight;
    }
  };
  Player.prototype.stillAsNoted = function () {
    for (var i = 0; i < this.notes.length; i++) {
      var s = this.notes[i];
      if (s.action !== this.mixer._actions[i] || s.time !== s.action.__time || s.weight !== s.action.__weight) return false;
    }
    return this.notes.length === this.mixer._nActiveActions;
  };
  // Everything as if nothing had been put off. worlds: computes the matrices of its parts from the bones.
  Player.prototype.settle = function (worlds) {
    this.reach = -1;
    if (this.behind && worlds) {
      if (this.noted) {
        var still = this.stillAsNoted();
        this.turn(true); worlds(this);
        if (still) this.pending = false;
      } else worlds(this);
    }
    if (this.pending) this.turn(false);
    this.pending = this.behind = this.noted = false;
  };
  // Its bones depend on nothing but its time and weight. Not so splines, which keep something of the time before, and
  // actions that begin, fade or end: without any weight three.js mixes the first state with what is in its buffers.
  function steady(a) {
    var plan = a.__dyaPlan;
    return a.enabled && a._startTime === null && a._weightInterpolant === null && a.weight > 0 &&
      (a.clampWhenFinished || a.loop === 2201 && a.repetitions === Infinity) && plan !== undefined && plan.simple && plan.tracks === a._interpolants;
  }
  var putOff = null;                           // the player whose actions go on without the bones
  var update = MP.update;
  MP.update = function (delta) {
    var p = this.__dyaPlayer, i;
    if (p === undefined) { p = this.__dyaPlayer = this._root.__dyaPlayer = new Player(this); playersMade++; }
    var late = laterPlayers && p.unseen && !p.touched && this._root.__dyaPlayer === p;
    for (i = 0; late && i < this._nActiveActions; i++) late = steady(this._actions[i]);
    if (!late) { if (p.pending || p.behind) p.settle(worldsOf); return update.call(this, delta); }
    var n = this._nActiveBindings, accu = this._accuIndex;
    putOff = p; this._nActiveBindings = 0;
    try { return update.call(this, delta); } finally { putOff = null; this._nActiveBindings = n; this._accuIndex = accu; }
  };
  ['_activateAction', '_deactivateAction', 'stopAllAction'].forEach(function (k) {
    var f = MP[k];
    MP[k] = function (a) {
      var p = this.__dyaPlayer;
      if (p !== undefined) p.settle(worldsOf);
      var r = f.call(this, a);
      if (p !== undefined && k === 'stopAllAction') p.touched = false;   // the next action begins with the bones as they are
      return r;
    };
  });
  // the page looks at a player, or at everything
  var O3 = THREE.Object3D.prototype;
  function look(o) {
    var p = playerOf(o);
    if (p) p.settle(worldsOf);
    else for (var i = 0; i < players.length; i++) players[i].settle(worldsOf);
    return p;
  }
  ['traverse', 'traverseVisible', 'clone', 'copy', 'getObjectById'].forEach(function (k) {
    var f = O3[k];
    O3[k] = function () { look(this); if (k === 'copy' && arguments[0]) look(arguments[0]); return f.apply(this, arguments); };
  });
  var byName = O3.getObjectByName;
  O3.getObjectByName = function (name) {
    var p = look(this), o = byName.call(this, name);
    if (p && o && p.mixer._nActiveActions > 0 && !p.touched)
      p.touched = !o.isMesh || p.mixer._bindings.some(function (b) { return b.binding.node === o; });
    return o;
  };
  ['intersectObject', 'intersectObjects'].forEach(function (k) {
    var f = THREE.Raycaster.prototype[k];
    THREE.Raycaster.prototype[k] = function () { look(null); return f.apply(this, arguments); };
  });

  function patch(proto) {
    var stock = proto._update;
    proto._update = function (time, delta, direction, accu) {
      // disabled, not begun yet: nothing to win
      if (!this.enabled || this._startTime !== null) {
        if (putOff !== null) { putOff.pending = true; this.__weight = 0; }
        return stock.apply(this, arguments);
      }
      var t = this._updateTime(delta * this._updateTimeScale(time)), weight = this._updateWeight(time);
      if (putOff !== null) { putOff.pending = true; this.__time = t; this.__weight = weight; return; }
      pose(this, t, weight, accu);
    };
  }
  MP.clipAction = function () {                // the class is not exported: found at the first action
    var a = clipAction.apply(this, arguments);
    if (a) { patch(Object.getPrototypeOf(a)); MP.clipAction = clipAction; }
    return a;
  };
}
