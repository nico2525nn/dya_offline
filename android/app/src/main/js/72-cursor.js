// SPDX-License-Identifier: GPL-3.0-or-later
// ------------------------------------------------------------------ the bat cursor on a layer of its own
// The game draws the cursor into the frame, which then waits for the 3D scene to be drawn and for the display to take
// it: the cursor is seen where the finger was 30 to 50 ms ago. Here the same drawing goes to a small canvas, and
// native code (cursor.cc) puts it on the screen where the finger is by now, each time the panel reports it. Only
// places the finger has really been to: nothing is predicted.
// The game itself keeps its position: swings, bunts and pitches are judged as ever.
//
// How the drawing is found: the statement that draws the bat begins in a way that is looked for, and ends where its
// brackets close, so what is in it may change. Where the page moves the cursor in another way than cursor.cc expects,
// cursorChecked() notices. Either way the cursor is then drawn with the frame, as the game has it, and the player told.
var CURSOR_BEGIN = /switch\s*\(\s*opr_mode\s*\)\s*\{\s*case\s+1\s*:\s*if\s*\(\s*bat_x\s*!==?\s*-1\s*\)/g;   // the bat, and choosing how to pitch
var CURSOR_MARK = /(?:spt_cs1_c\s*\(\s*8\s*,\s*bat_x\s*,\s*bat_y\s*,\s*str_s\s*\)\s*;?\s*)+/g;   // where the pitch will go
function onlyMatch(re, code) {
  re.lastIndex = 0;
  var m = re.exec(code);
  if (!m || re.exec(code) || !/[;{}]\s*$/.test(code.slice(Math.max(0, m.index - 20), m.index))) return null;   // not a statement of its own
  return m;
}
// The end of the block whose bracket opens at or after i; -1 when that cannot be told for sure.
function blockEnd(code, i) {
  var depth = 0, last = '', end = Math.min(code.length, i + 60000);
  for (; i < end; i++) {
    var c = code[i];
    if (c === '"' || c === "'") {
      for (i++; i < end && code[i] !== c; i++) if (code[i] === '\\') i++; else if (code[i] === '\n') return -1;
    } else if (c === '`') return -1;
    else if (c === '/') {
      if (code[i + 1] === '/' || code[i + 1] === '*' || !/[\w$)\]]/.test(last)) return -1;   // a comment, or a regular expression
    } else if (c === '{') depth++;
    else if (c === '}' && --depth === 0) return i + 1;
    if (c > ' ') last = c;
  }
  return -1;
}
function isScript(code) { try { new Function(code); return true; } catch (e) { return false; } }
var gameChanged = '';   // which script does not fit, for the notice
function cursorScript(code) {
  var m = onlyMatch(CURSOR_BEGIN, code), end = m ? blockEnd(code, m.index) : -1;
  gameChanged = String(code.length);
  if (end < 0 || !isScript(code.slice(m.index, end))) {   // (a regular expression with brackets in it can mislead blockEnd)
    H.log(1, 'dya.js has changed: the cursor is drawn with the frame');
    H.gameChanged(gameChanged);
    return code;
  }
  var out = code.slice(0, m.index) + '__cursor(1);' + code.slice(m.index, end) + ';__cursor(2);' + code.slice(end);
  m = onlyMatch(CURSOR_MARK, out);
  if (!m) { H.log(1, 'dya.js has changed: the mark of a pitch is drawn with the frame'); return out; }
  end = m.index + m[0].length;
  return out.slice(0, m.index) + '__cursor(1);' + m[0] + ';__cursor(2);' + out.slice(end);
}

var fingerTouch = null, fingerDown = 0;   // the touch the game moves the bat with, as it last heard of it, and since when
var cursorCanvas = null, cursorCtx = null, cursorPage = null, cursorDrawn = false, cursorShown = false;
var cursorNext = null;   // what this frame has to tell cursor.cc, once it is known that nothing covers the cursor
var CTX_STATE = ['globalAlpha', 'lineWidth', 'strokeStyle', 'fillStyle'];
function ctxState(from, to) { for (var i = 0; i < CTX_STATE.length; i++) to[CTX_STATE[i]] = from[CTX_STATE[i]]; }

// The page clears its canvas, or paints it over (the black between two batters): a picture without a cursor so far.
var cursorWatched = null;
function wholeCanvas(c, x, y, w, h) { return !(x > 0) && !(y > 0) && w >= c.canvas.width * .9 && h >= c.canvas.height * .9; }
function cursorWatch(c) {
  if (cursorWatched === c) return;
  cursorWatched = c;
  var clear = c.clearRect, fill = c.fillRect;
  c.clearRect = function (x, y, w, h) {
    if (wholeCanvas(this, x, y, w, h)) cursorDrawn = false;
    return clear.call(this, x, y, w, h);
  };
  c.fillRect = function (x, y, w, h) {
    if (cursorDrawn && wholeCanvas(this, x, y, w, h) && this.globalAlpha === 1 && /^(#|black)/.test(this.fillStyle)) cursorDrawn = false;
    return fill.call(this, x, y, w, h);
  };
}

// The page has the finger at x, y (page px) and the cursor there: is that where cursor.cc would have put it by the picture
// before? Batters change and the game puts the bat back, so only when it goes on being wrong.
var cursorBefore = null, cursorWrong = 0;
function cursorChecked(now) {
  var b = cursorBefore;
  cursorBefore = now;
  if (!now || !b || b.down !== now.down || b.id !== now.id) return;
  var dx = (now.fx - b.fx) * b.k, dy = (now.fy - b.fy) * b.k, way = Math.hypot(dx, dy);
  if (way < 1.5) return;
  var x = Math.max(now.x0, Math.min(now.x1, b.x + dx)), y = Math.max(now.y0, Math.min(now.y1, b.y + dy));
  if (Math.hypot(now.x - x, now.y - y) <= 1 + way * .25) cursorWrong = 0;
  else if (++cursorWrong === 20) {
    H.log(1, 'the game moves its cursor in another way now: it is drawn with the frame');
    H.gameChanged(gameChanged);
  }
}

// 1: the cursor is drawn now, 2: done
G.__cursor = function (what) {
  if (what === 2) { cursorEnd(); return; }
  var c = G.ctx, main = c && c.canvas;
  if (cursorPage || !main || !main._box || G.run_mode !== 10 || !(G.bat_x >= 0) || cursorWrong >= 20 || !H.cursor()) return;
  var half = (G.opr_mode === 2 ? 122 : 60) * G.str_s * G.ltl, size = Math.ceil(half / 16) * 32;   // the largest thing in it
  if (!(size > 0 && size < 2048)) return;
  cursorWatch(c);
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
  cursorDrawn = true;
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
  if (!(x1 >= x0 && y1 >= y0)) { on = false; x0 = y0 = -1e6; x1 = y1 = 1e6; }   // no numbers
  var now = on ? { x: x, y: y, k: .5 * s / G.lt, fx: t.pageX, fy: t.pageY, x0: x0, y0: y0, x1: x1, y1: y1,
    down: fingerDown, id: t.identifier } : null;
  cursorChecked(now);
  cursorNext = [cursorCanvas.__canvasId, x, y, size * s, on ? now.k : 0, on ? now.fx : 0, on ? now.fy : 0, x0, y0, x1, y1, on ? now.down : 0, on ? now.id : 0];
}
function cursorFrameEnd() {
  cursorEnd();
  var next = cursorNext, show = cursorDrawn && G.run_mode === 10;
  cursorNext = null;
  if (show && next) H.cursor.apply(H, next);
  else if (!show && cursorShown) H.cursor(-1);
  cursorShown = show;
}
