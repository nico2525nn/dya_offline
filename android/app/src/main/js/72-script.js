// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ what dya.js looks like
// Read once while it is loaded: shortcuts that rely on something in it are only taken when it is there.
function editScript(rel, code) {
  if (rel !== 'dya.js') return code;
  lightProbes = code.indexOf('LightProbe') >= 0;   // 21-shaders.js
  // bones are looked up each time they are used, never kept: 73-mixer.js relies on it
  laterPlayers = code.split('getObjectByName').slice(0, -1).every(function (s) { return /var chpt\d?=[^;=]{1,60}\.$/.test(s.slice(-80)); });
  if (!laterPlayers) {
    H.log(1, 'dya.js has changed: players out of the picture are animated too');
    H.gameChanged(String(code.length));
  }
  return cursorScript(code);
}
