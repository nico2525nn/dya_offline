// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ the bat cursor on a layer of its own
// The game draws the cursor into the frame, which then waits for the 3D scene to be drawn and for the display to take
// it: the cursor is seen where the finger was 30 to 50 ms ago. Here the same drawing goes to a small canvas, and
// native code (cursor.cc) puts it on the screen where the finger is by now, each time the panel reports it. Only
// places the finger has really been to: nothing is predicted.
// The game itself keeps its position: swings, bunts and pitches are judged as ever.
var CURSOR_EDITS = [   // dya.js: [from, to]
  ['camera.lookAt(cmr_lk_x,cmr_lk_y,cmr_lk_z);ctx.clearRect(0,0,ww,wh);if(ball_mode==0){',
   'camera.lookAt(cmr_lk_x,cmr_lk_y,cmr_lk_z);ctx.clearRect(0,0,ww,wh);__cursor(0);if(ball_mode==0){'],
  // choosing where to pitch
  ['spt_cs1_c(8,bat_x,bat_y,str_s);spt_cs1_c(8,bat_x,bat_y,str_s)}',
   '__cursor(1);spt_cs1_c(8,bat_x,bat_y,str_s);spt_cs1_c(8,bat_x,bat_y,str_s);__cursor(2)}'],
  // the bat, and choosing how to pitch: one switch statement
  ['switch(opr_mode){case 1:if(bat_x!=-1){var a_prm_pw=prm_pw;', '__cursor(1);switch(opr_mode){case 1:if(bat_x!=-1){var a_prm_pw=prm_pw;'],
  ['spt_cs1_c(106,bat_x,bat_y,str_s)}};break;default:}}}else{', 'spt_cs1_c(106,bat_x,bat_y,str_s)}};break;default:};__cursor(2)}}else{']
];
function cursorScript(code) {
  var out = code;
  for (var i = 0; i < CURSOR_EDITS.length; i++) {
    var parts = out.split(CURSOR_EDITS[i][0]);
    if (parts.length !== 2) { H.log(1, 'dya.js has changed: the cursor is drawn with the frame'); return code; }
    out = parts.join(CURSOR_EDITS[i][1]);
  }
  return out;
}

var fingerTouch = null, fingerDown = 0;   // the touch the game moves the bat with, as it last heard of it, and since when
var cursorCanvas = null, cursorCtx = null, cursorPage = null, cursorDrawn = false, cursorShown = false;
var CTX_STATE = ['globalAlpha', 'lineWidth', 'strokeStyle', 'fillStyle'];
function ctxState(from, to) { for (var i = 0; i < CTX_STATE.length; i++) to[CTX_STATE[i]] = from[CTX_STATE[i]]; }

// 0: the frame begins, 1: the cursor is drawn now, 2: done
G.__cursor = function (what) {
  if (what === 0) { cursorDrawn = false; return; }
  if (what === 2) { cursorEnd(); return; }
  var c = G.ctx, main = c && c.canvas;
  if (cursorPage || !main || !main._box || G.run_mode !== 10 || !(G.bat_x >= 0) || !H.cursor()) return;
  var half = (G.opr_mode === 2 ? 122 : 60) * G.str_s * G.ltl, size = Math.ceil(half / 16) * 32;   // the largest thing in it
  if (!cursorCanvas) { cursorCanvas = document.createElement('canvas'); cursorCanvas.width = cursorCanvas.height = size; cursorCtx = cursorCanvas.getContext('2d'); }
  if (cursorCanvas.width < size || cursorCanvas.width > size * 2) cursorCanvas.width = cursorCanvas.height = size;
  size = cursorCanvas.width;
  cursorCtx.setTransform(1, 0, 0, 1, 0, 0);
  if (!cursorDrawn) cursorCtx.clearRect(0, 0, size, size);
  // whole pixels between the two canvases: the same drawing, moved
  cursorCtx.setTransform(1, 0, 0, 1, size / 2 - Math.round(G.bat_x * G.ltl), size / 2 - Math.round(G.bat_y * G.ltl));
  ctxState(c, cursorCtx);
  cursorPage = c;
  G.ctx = cursorCtx;
};
function cursorEnd() {   // also after a frame that ended in an error
  var c = cursorPage;
  if (!c) return;
  cursorPage = null;
  G.ctx = c;
  ctxState(cursorCtx, c);
  cursorDrawn = cursorShown = true;
  var box = c.canvas._box, s = box.w / c.canvas.width, ltl = G.ltl, size = cursorCanvas.width;
  var x = box.x + Math.round(G.bat_x * ltl) * s, y = box.y - (c.canvas._fixed ? 0 : scrollY) + Math.round(G.bat_y * ltl) * s;
  // only while the game follows this finger: it then holds exactly the position it was told last
  var t = G.dmd === 3 ? null : fingerTouch, on = !!t && ((t.pageX / G.lt | 0) - G.qwx) / ltl === G.bat_stx && (t.pageY / G.lt | 0) / ltl === G.bat_sty;
  // the cursor moves half as far as the finger, inside the limits of the game's bat_area()
  var x0 = -1e6, y0 = -1e6, x1 = 1e6, y1 = 1e6;
  if (G.cmr_st === 0 || G.opr_mode === 2 && G.pitch_opr_flg < 3) {
    // the ball may touch the zone from outside (y) or hang over its other side (x), as there
    var h = G.cmr_st === 0 ? 0 : 38 * G.str_s, left = h ? G.str_x2 : G.str_x1, right = h ? G.str_x1 : G.str_x2, px = ltl * s;
    x0 = x + (left - h - G.bat_x) * px; x1 = x + (right + h - G.bat_x) * px;
    y0 = y + (G.str_y1 - h - G.bat_y) * px; y1 = y + (G.str_y2 + h - G.bat_y) * px;
  }
  H.cursor(cursorCanvas.__canvasId, x, y, size * s, on ? .5 * s / G.lt : 0, on ? t.pageX : 0, on ? t.pageY : 0, x0, y0, x1, y1, on ? fingerDown : 0, on ? t.identifier : 0);
}
function cursorFrameEnd() {
  cursorEnd();
  if (!cursorShown || cursorDrawn && G.run_mode === 10) return;
  cursorShown = false;
  H.cursor(-1);
}
