// SPDX-License-Identifier: GPL-3.0-or-later
// js/72-cursor.js by itself: the cursor's drawing goes to its own canvas, and the page's is as it was afterwards.
// cursor_test.js [DYA.JS]: also that the edits still fit the game's script.
'use strict';
const assert = require('assert');
const fs = require('fs');
const path = require('path');
const source = fs.readFileSync(path.join(__dirname, '../../../android/app/src/main/js/72-cursor.js'), 'utf8');

function context(name) {
  const c = { name, log: [], globalAlpha: 1, lineWidth: 1, strokeStyle: '#000', fillStyle: '#000', canvas: { width: 640, height: 1200, __canvasId: name === 'own' ? 7 : 1 } };
  for (const f of ['setTransform', 'clearRect', 'fillRect', 'arc', 'drawImage']) c[f] = (...a) => c.log.push([f, ...a]);
  return c;
}
function game(more) {
  const H = { can: true, logs: [], sent: [], told: [], gameChanged: (v) => H.told.push(v), log: (l, m) => H.logs.push(m), cursor: (...a) => a.length ? void H.sent.push(a) : H.can };
  const G = Object.assign({ ctx: context('page'), run_mode: 10, opr_mode: 1, cmr_st: 0, dmd: 1, str_s: 1, ltl: 1, lt: .5, qwx: 0, bat_x: 300, bat_y: 700,
    bat_stx: 200, bat_sty: 400, str_x1: 250, str_x2: 400, str_y1: 600, str_y2: 800, pitch_opr_flg: 0 }, more);
  G.ctx.canvas._box = { x: 0, y: 0, w: 320 };
  const own = context('own'), document = { createElement: () => Object.assign(own.canvas, { getContext: () => own }) };
  const js = new Function('G', 'H', 'document', 'scrollY', source + ';return {cursorScript, frameEnd: cursorFrameEnd, touch(t, at) { fingerTouch = t; fingerDown = at; }}')(G, H, document, 0);
  return { G, H, own, page: G.ctx, ...js };
}
const tests = {
  'the drawing goes to a canvas of its own'() {
    const t = game();
    t.touch({ pageX: 100, pageY: 200, identifier: 3 }, 55);
    t.G.__cursor(1);
    assert.strictEqual(t.G.ctx, t.own);
    t.G.ctx.globalAlpha = .35; t.G.ctx.arc(300, 700, 10);
    t.G.__cursor(2); t.frameEnd();
    assert.strictEqual(t.G.ctx, t.page);
    assert.strictEqual(t.page.globalAlpha, .35);   // as if it had been drawn there
    assert.ok(!t.page.log.some((l) => l[0] === 'arc'));
    const [canvas, x, y, size, k, fx, fy, x0, y0, x1, y1, down, id] = t.H.sent[0];
    assert.deepStrictEqual([canvas, x, y, k, fx, fy, down, id], [7, 150, 350, .5, 100, 200, 55, 3]);
    assert.deepStrictEqual([x0, y0, x1, y1], [125, 300, 200, 400]);   // the zone, CSS px
    assert.ok(size * 2 >= 120);
  },
  'it goes with the finger only while the game does'() {
    for (const [more, touch] of [[{ dmd: 3 }, { pageX: 100, pageY: 200, identifier: 0 }], [{}, { pageX: 101, pageY: 200, identifier: 0 }], [{}, null]]) {
      const t = game(more);
      t.touch(touch, 1); t.G.__cursor(1); t.G.__cursor(2); t.frameEnd();
      assert.strictEqual(t.H.sent[0][4], 0);
    }
  },
  'an error in the middle'() {
    const t = game();
    t.G.__cursor(1); t.frameEnd();
    assert.strictEqual(t.G.ctx, t.page);
  },
  'gone when the game does not draw it'() {
    const t = game();
    t.G.__cursor(1); t.G.__cursor(2); t.frameEnd();
    t.page.clearRect(0, 0, 640, 1200); t.frameEnd(); t.page.clearRect(0, 0, 640, 1200); t.frameEnd();
    assert.deepStrictEqual(t.H.sent.map((a) => a[0]), [7, -1]);
    t.G.__cursor(1); t.G.__cursor(2); t.frameEnd(); t.G.run_mode = 3; t.frameEnd();   // the pause menu: no more such frames
    assert.deepStrictEqual(t.H.sent.map((a) => a[0]), [7, -1, 7, -1]);
  },
  'gone under what covers the whole picture'() {
    for (const [alpha, fill, w, sent] of [[1, '#000', 640, []], [.5, '#000', 640, [7]], [1, 'rgba(0,0,0,.5)', 640, [7]], [1, '#000', 300, [7]]]) {
      const t = game();
      t.G.__cursor(1); t.G.__cursor(2);
      t.page.globalAlpha = alpha; t.page.fillStyle = fill; t.page.fillRect(0, 0, w, 1200); t.frameEnd();
      assert.deepStrictEqual(t.H.sent.map((a) => a[0]), sent);
      assert.strictEqual(t.page.log.filter((l) => l[0] === 'fillRect').length, 1);
    }
    const t = game();   // it was there before: hidden once, and back afterwards
    for (const black of [0, 1, 1, 0]) {
      t.page.clearRect(0, 0, 640, 1200); t.G.__cursor(1); t.G.__cursor(2);
      if (black) t.page.fillRect(0, 0, 640, 1200);
      t.frameEnd();
    }
    assert.deepStrictEqual(t.H.sent.map((a) => a[0]), [7, -1, 7]);
  },
  'a display that cannot: as the game has it'() {
    const t = game(); t.H.can = false;
    t.G.__cursor(1);
    assert.strictEqual(t.G.ctx, t.page);
    t.G.__cursor(2); t.frameEnd();
    assert.strictEqual(t.H.sent.length, 0);
  },
  'another version of the game keeps its script'() {
    const t = game();
    assert.strictEqual(t.cursorScript('var a=1'), 'var a=1');
    assert.strictEqual(t.H.logs.length, 1);
    assert.deepStrictEqual(t.H.told, ['7']);
  },
  'what is drawn may change, where it begins may not'() {
    const fit = (code) => { const t = game(); return t.cursorScript(code) === code ? 0 : t.H.told.length ? -1 : 1; };
    const b = 'a();switch(opr_mode){case 1:if(bat_x!=-1){', m = 'if(q){spt_cs1_c(8,bat_x,bat_y,str_s);spt_cs1_c(8,bat_x,bat_y,str_s)};';
    assert.strictEqual(fit(m + b + 'x("}{",\'}\\\'\',a/2)};break;default:}}else{y()}'), 1);
    const t = game();
    assert.strictEqual(t.cursorScript(m + b + 'x()};break};z()'), 'if(q){__cursor(1);spt_cs1_c(8,bat_x,bat_y,str_s);spt_cs1_c(8,bat_x,bat_y,str_s);__cursor(2);};a();__cursor(1);switch(opr_mode){case 1:if(bat_x!=-1){x()};break};__cursor(2);;z()');
    assert.strictEqual(fit('a();switch (opr_mode) { case 1: if (bat_x !== -1) { x() } }'), 1);   // written out, and no mark
    for (const code of [b + 'x()}};' + b + 'x()}}', b + 'x(/}/)}}', b + 'x(`}`)}}', b + 'if(a)/}}/.test(x);y()}}', b + '/*}*/}}', b, 'if(a)switch(opr_mode){case 1:if(bat_x!=-1){x()}}']) assert.strictEqual(fit(code), 0, code);
  },
  'another way to move the cursor is noticed, a new batter is not'() {
    for (const [factor, wrong] of [[2, false], [1, true]]) {
      const t = game();
      for (let i = 0; i < 60; i++) {
        const x = 100 + (i % 20) * 4;   // CSS px; the game's: twice as many
        t.touch({ pageX: x, pageY: 200, identifier: 0 }, 1);
        t.G.bat_stx = x * 2; t.G.bat_x = 270 + (x - 100) * 2 / factor + (i % 15 === 14 ? 30 : 0);
        t.page.clearRect(0, 0, 640, 1200); t.G.__cursor(1); t.G.__cursor(2); t.frameEnd();
      }
      assert.strictEqual(t.H.told.length, wrong ? 1 : 0);
      assert.strictEqual(t.H.sent[t.H.sent.length - 1][0], wrong ? -1 : 7);
    }
  }
};
for (const [name, f] of Object.entries(tests)) { f(); console.log('ok   ' + name); }
if (process.argv[2]) {
  const t = game(), code = fs.readFileSync(process.argv[2], 'utf8'), out = t.cursorScript(code);
  assert.deepStrictEqual(t.H.logs, []);
  assert.strictEqual(out.split('__cursor(').length - 1, 4);
  new Function(out);   // it can still be parsed
  console.log('ok   the edits fit ' + process.argv[2]);
}
