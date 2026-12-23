// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ Web Audio (the subset used)
var audioBuffers = {}, audioSeq = 1, audioPending = {};
function AudioParam(v) { this.value = v; this.defaultValue = v; }
AudioParam.prototype.setValueAtTime = function (v) { this.value = v; return this; };
AudioParam.prototype.linearRampToValueAtTime = function (v) { this.value = v; return this; };
AudioParam.prototype.exponentialRampToValueAtTime = function (v) { this.value = v; return this; };
AudioParam.prototype.cancelScheduledValues = function () { return this; };
function AudioNode(ctx) { this.context = ctx; this._outs = []; this.numberOfInputs = 1; this.numberOfOutputs = 1; this.channelCount = 2; }
AudioNode.prototype = Object.create(EventTarget.prototype);
AudioNode.prototype.connect = function (n) { this._outs.push(n); return n; };
AudioNode.prototype.disconnect = function () { this._outs = []; };
function GainNode(ctx) { AudioNode.call(this, ctx); this.gain = new AudioParam(1); }
GainNode.prototype = Object.create(AudioNode.prototype);
function AudioBuffer(id, frames, channels, rate, ctxRate) {
  this._id = id;
  this.sampleRate = ctxRate;
  this.length = Math.round(frames * ctxRate / rate);
  this.duration = frames / rate;
  this.numberOfChannels = channels;
}
AudioBuffer.prototype.getChannelData = function () { return new Float32Array(this.length); };
function AudioBufferSourceNode(ctx) { AudioNode.call(this, ctx); this.buffer = null; this.loop = false; this.playbackRate = new AudioParam(1); this.onended = null; this._voice = 0; }
AudioBufferSourceNode.prototype = Object.create(AudioNode.prototype);
function chainGain(node, depth) {
  // product of the gains on the first path to the destination (or 0 if it never reaches it)
  if (node instanceof AudioDestinationNode) return 1;
  if (depth > 8) return 0;
  var best = 0;
  for (var i = 0; i < node._outs.length; i++) {
    var o = node._outs[i];
    var g = chainGain(o, depth + 1);
    if (o instanceof GainNode) g *= o.gain.value;
    best += g;
  }
  return best;
}
AudioBufferSourceNode.prototype.start = function (when, offset, duration) {
  if (!this.buffer || this._started) return;
  this._started = true;
  var g = chainGain(this, 0);
  this._voice = H.audioPlay(this.buffer._id, +offset || 0, duration === undefined ? -1 : +duration, g);
  var self = this;
  var ms = ((duration === undefined ? this.buffer.duration - (+offset || 0) : +duration) * 1000) | 0;
  if (this.onended || (this.__ls && this.__ls.ended)) G.setTimeout(function () { self.dispatchEvent(new Event('ended')); }, Math.max(0, ms));
};
AudioBufferSourceNode.prototype.stop = function () { if (this._voice) H.audioStop(this._voice); };
function AudioDestinationNode(ctx) { AudioNode.call(this, ctx); this.maxChannelCount = 2; }
AudioDestinationNode.prototype = Object.create(AudioNode.prototype);
function AudioContext() {
  this.sampleRate = H.audioRate();
  this.destination = new AudioDestinationNode(this);
  this.state = 'running';
  this._t0 = H.now();
  this.listener = {};
  this.onstatechange = null;
}
AudioContext.prototype = Object.create(EventTarget.prototype);
Object.defineProperty(AudioContext.prototype, 'currentTime', { get: function () { return (H.now() - this._t0) / 1000; } });
AudioContext.prototype.resume = function () { this.state = 'running'; return Promise.resolve(); };
AudioContext.prototype.suspend = function () { return Promise.resolve(); };
AudioContext.prototype.close = function () { this.state = 'closed'; return Promise.resolve(); };
AudioContext.prototype.createGain = function () { return new GainNode(this); };
AudioContext.prototype.createBufferSource = function () { return new AudioBufferSourceNode(this); };
AudioContext.prototype.decodeAudioData = function (ab, ok, err) {
  var ctx = this;
  return new Promise(function (resolve, reject) {
    var id = audioSeq++;
    audioPending[id] = function (good) {
      var info = good ? H.audioBufferInfo(id) : null;
      if (info) {
        var buf = new AudioBuffer(id, info[0], info[1], info[2], ctx.sampleRate);
        if (ok) { try { ok(buf); } catch (e) { reportError(e); } }
        resolve(buf);
      } else {
        var e = new Error('Unable to decode audio data');
        if (err) { try { err(e); } catch (e2) { reportError(e2); } }
        reject(e);
      }
    };
    if (!(ab instanceof ArrayBuffer)) { setTimeoutInternal(function () { var f = audioPending[id]; delete audioPending[id]; f(false); }); return; }
    H.decodeAudio(id, ab);
    if (ab.transfer) ab.transfer(0);   // detached, as the specification says: the page still holds it
  });
};
G.AudioContext = G.webkitAudioContext = AudioContext;
G.GainNode = GainNode; G.AudioBufferSourceNode = AudioBufferSourceNode; G.AudioBuffer = AudioBuffer;
