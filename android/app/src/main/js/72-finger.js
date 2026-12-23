// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ the bat cursor and the finger
// The game reads touches when a frame begins and draws the cursor last, to be seen some 25 to 40 ms later.
// Here the cursor is drawn where the finger will be by then (native: finger.cc). The game's own position is
// put back right after drawing: swings, bunts and pitches are judged by where the finger really was.
var CURSOR_EDITS = [   // dya.js: [from, to]
  // choosing where to pitch
  ['spt_cs1_c(8,bat_x,bat_y,str_s);spt_cs1_c(8,bat_x,bat_y,str_s)}',
   '__cursor(true);spt_cs1_c(8,bat_x,bat_y,str_s);spt_cs1_c(8,bat_x,bat_y,str_s);__cursor(false)}'],
  // the bat, and choosing how to pitch: one switch statement
  ['switch(opr_mode){case 1:if(bat_x!=-1){var a_prm_pw=prm_pw;', '__cursor(true);switch(opr_mode){case 1:if(bat_x!=-1){var a_prm_pw=prm_pw;'],
  ['spt_cs1_c(106,bat_x,bat_y,str_s)}};break;default:}}}else{', 'spt_cs1_c(106,bat_x,bat_y,str_s)}};break;default:};__cursor(false)}}else{']
];
function editScript(rel, code) {
  if (rel !== 'dya.js') return code;
  lightProbes = code.indexOf('LightProbe') >= 0;   // 21-shaders.js
  // bones are looked up each time they are used, never kept: 73-mixer.js relies on it
  laterPlayers = code.split('getObjectByName').slice(0, -1).every(function (s) { return /var chpt\d?=[^;=]{1,60}\.$/.test(s.slice(-80)); });
  if (!laterPlayers) H.log(1, 'dya.js has changed: players out of the picture are animated too');
  var out = code;
  for (var i = 0; i < CURSOR_EDITS.length; i++) {
    var parts = out.split(CURSOR_EDITS[i][0]);
    if (parts.length !== 2) { H.log(1, 'dya.js has changed: the cursor stays where the touches were'); return code; }
    out = parts.join(CURSOR_EDITS[i][1]);
  }
  return out;
}

var fingerTouch = null;    // the touch the game moves the bat with, as it last heard of it
var truePosition = null;   // the game's position while the cursor is drawn elsewhere
G.__cursor = function (drawing) {
  if (!drawing) { cursorBack(); return; }
  if (!fingerTouch || G.run_mode !== 10 || G.dmd === 3) return;   // dmd 3: the mouse version, which jumps to the touch
  if (!(G.bat_x >= 0)) return;   // -1: nowhere, not drawn (between pitches, also with the finger down)
  // only while the game follows this finger: it then holds exactly the position it was told last
  var lt = G.lt, ltl = G.ltl, x = fingerTouch.pageX, y = fingerTouch.pageY;
  if (((x / lt | 0) - G.qwx) / ltl !== G.bat_stx || (y / lt | 0) / ltl !== G.bat_sty) return;
  var d = H.fingerAhead(x, y);
  if (!d) return;
  // the bat moves half as far as the finger, inside the game's limits
  var bx = G.bat_x + d[0] / lt / ltl / 2, by = G.bat_y + d[1] / lt / ltl / 2;
  if (!isFinite(bx) || !isFinite(by)) return;
  truePosition = [G.bat_x, G.bat_y];
  G.bat_x = Math.max(0, bx);
  G.bat_y = by;
  G.bat_area();
};
function cursorBack() {   // also after a frame that ended in an error
  if (!truePosition) return;
  G.bat_x = truePosition[0];
  G.bat_y = truePosition[1];
  truePosition = null;
}
