// SPDX-License-Identifier: GPL-3.0-or-later
// measurement harness (debuggable builds, stored copy only): seeded Math.random from the start and
// no animation frames until the game has loaded, so that every run starts from the same state
(function () {
  Date.prototype.getHours = function () { return HOUR; };   // lab.py; the stadium depends on it
  var R = __rt, H = __host, seed = 4242;
  Math.random = function () { seed = (seed + 0x6D2B79F5) >>> 0; var t = seed; t = Math.imul(t ^ (t >>> 15), t | 1); t ^= t + Math.imul(t ^ (t >>> 7), t | 61); return ((t ^ (t >>> 14)) >>> 0) / 4294967296; };
  var E = globalThis.__labEarly = { held: 0, ready: false, t0: H.now() };
  var f = R.frame;
  R.frame = function (ts) {
    if (!E.ready) {
      var ok = typeof gldt !== 'undefined' && gldt_mx > 0 && gldt >= gldt_mx && typeof renderer !== 'undefined';
      E.loaded = ok;
      if (!ok && H.now() - E.t0 < 30000 || ok && !globalThis.__lab && H.now() - E.t0 < 60000) { E.held++; return true; }
      E.ready = true; E.timeout = !ok;
    }
    return f(ts);
  };
})();
