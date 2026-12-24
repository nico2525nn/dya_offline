#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""cursor_edges.py [WAY ...]: at the ends of the strike zone, is the bat cursor on the screen where the game has it?

The game's own numbers can be right while the picture is not: in v1.1.3 the cursor's layer had the size it got in the
field, reached the left edge of the screen with a left-hander and was held there by Android, short of the zone's line.
So this plays that way: into the field, where a pitch is aimed, then at bat; a finger (latency.py's virtual panel) pulls the
cursor into two opposite corners of the zone, for both sides of the plate and every WAY (-1 as shipped, 0 page, 1 front,
2 turns; all by default). A frame drawn into the cursor for the test is looked for in a screenshot: its middle has to be
where the game has the bat, its size whole. The game has to have the bat at the limits, too.

  D=emulator-5554 PORT=9380 LAB_TAPS=... tools/lab/cursor_edges.py      (as for latency.py; needs Pillow)
A debuggable build. Pictures of what is wrong go to $LAB_OUT. Exit code 1: something is off, 2: could not be tested."""
import io, json, os, subprocess, sys, time
from PIL import Image, ImageChops
WAYS = [int(a) for a in sys.argv[1:]] or [-1, 0, 1, 2]; sys.argv = sys.argv[:1]
from latency import D, Panel, js, to_bat
OUT = os.environ.get('LAB_OUT') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'lab')
NEAR = 4   # device px
HALF = 40  # of the frame, in units of the zone's scale; the cursor's canvas has room for 60

HOOK = '''(function () { var G = globalThis; if (G.__edges) return "ok";
  var E = G.__edges = {size: 0, field: 0}, cursor = G.__cursor, tell = __host.cursor;
  if (!cursor) return "no cursor of its own";
  G.__cursor = function (what) {
    if (what === 2 && opr_mode === 1 && bat_x >= 0) {
      var h = %d * str_s * ltl;
      ctx.save(); ctx.globalAlpha = 1; ctx.strokeStyle = "#ff00ff"; ctx.lineWidth = 3 * ltl;
      ctx.strokeRect(bat_x * ltl - h, bat_y * ltl - h, 2 * h, 2 * h); ctx.restore();
    }
    return cursor(what);
  };
  __host.cursor = function () {
    if (arguments.length > 3) { E.size = arguments[3]; if (opr_mode === 2) E.field = arguments[3]; }
    return tell.apply(__host, arguments);
  };
  return "ok"; })()''' % HALF
STATE = '''(function () { var c = ctx.canvas, b = c._box, k = b.w / c.width * ltl * devicePixelRatio;
  return JSON.stringify({x: b.x * devicePixelRatio + bat_x * k, y: b.y * devicePixelRatio + bat_y * k, side: 2 * %d * str_s * k,
    bat: [bat_x, bat_y], zone: [str_x1, str_y1, str_x2, str_y2], at: [run_mode, opr_mode, cmr_st, ball_mode]}); })()''' % HALF

def give_up(why):
    print('cannot be tested:', why); sys.exit(2)

def until(what, seconds, each=None):
    t = time.time()
    while js(f'String(!!({what}))') != 'true':
        if time.time() - t > seconds: return False
        if each: each()
        time.sleep(.2)
    return True

def through_the_field(panel):
    """True: at bat the cursor still has the canvas of the field. The sides change as after the score board (the game's own function), a pitch is aimed with the finger, and back."""
    if js(HOOK) != 'ok': give_up('this build does not draw the cursor apart')
    if not until('run_mode === 10 && ball_mode === 0 && (opr_mode === 1 || opr_mode === 2)', 10): give_up('no match: ' + js(STATE))
    js('if (opr_mode === 1) chg_adv2(); "ok"')
    if not until('opr_mode === 2 && pitch_opr_flg === 1 && black_cover_c === 0', 15): give_up('not in the field: ' + js(STATE))
    panel.at(.4, .6); panel.delay(100); panel.at(.45, .62)
    if not until('__edges.field > 0', 5): give_up('no cursor was shown in the field')
    panel.at(.45, .62, 0); time.sleep(.3); # the camera first, as at the third out; and no cursor until the next touch: one drawn in a frame that still has the
    # field's zoom gets a canvas far too large, and the next a new one, of the right size
    js('bat_x = -1; thr_cmr_ps(31); chg_adv2(); "ok"')
    if not until('opr_mode === 1 && cmr_st === 0 && ball_mode === 0 && black_cover_c === 0 && str_x1 > 0', 15): give_up('not at bat again: ' + js(STATE))
    time.sleep(1)
    panel.at(.5, .55); time.sleep(.4); field, size = json.loads(js('JSON.stringify([__edges.field, __edges.size])')); panel.at(.5, .55, 0); time.sleep(.6)
    return size >= field

def screen():
    png = subprocess.run(['adb', '-s', D, 'exec-out', 'screencap', '-p'], capture_output=True).stdout
    return Image.open(io.BytesIO(png)).convert('RGB')

def frame(im):
    r, g, b = im.split()
    def high(c): return c.point(lambda v: 255 if v > 190 else 0)
    return ImageChops.multiply(ImageChops.multiply(high(r), high(b)), g.point(lambda v: 255 if v < 90 else 0)).getbbox()

def look(panel, way, batter, dx, dy):
    x0, y0, x1, y1 = .5 - dx * .3, .55, .5 + dx * .46, .55 + dy * .2
    panel.at(x0, y0); panel.delay(60)
    for i in range(1, 41):
        panel.at(x0 + (x1 - x0) * i / 40, y0 + (y1 - y0) * i / 40); panel.delay(8)
    time.sleep(.7)
    s = json.loads(js(STATE)); im = screen(); box = frame(im); after = json.loads(js(STATE))
    panel.at(x1, y1, 0); time.sleep(.3)
    if s['at'] != [10, 1, 0, 0] or after['bat'] != s['bat']: give_up('the game went on meanwhile: %s' % s)
    wrong = []; zone = s['zone']; limit = [zone[0 if dx < 0 else 2], zone[1 if dy < 0 else 3]]
    if max(abs(a - b) for a, b in zip(s['bat'], limit)) > 1:
        wrong.append('the game has the bat at %.0f,%.0f, the limit is %.0f,%.0f' % (*s['bat'], *limit))
    if not box: wrong.append('no cursor on the screen')
    else:
        x, y, w, h = (box[0] + box[2]) / 2, (box[1] + box[3]) / 2, box[2] - box[0], box[3] - box[1]
        if max(abs(x - s['x']), abs(y - s['y'])) > NEAR: wrong.append('shown at %.0f,%.0f instead of %.0f,%.0f' % (x, y, s['x'], s['y']))
        if min(w, h) < s['side'] - NEAR: wrong.append('cut off: %dx%d of %.0f' % (w, h, s['side']))
    name = f"way {way:2}, {batter}-hander, {'left' if dx < 0 else 'right'} {'top' if dy < 0 else 'bottom'}"
    print(('WRONG  ' if wrong else 'ok     ') + name + (': ' + '; '.join(wrong) if wrong else ''), flush=True)
    if wrong:
        os.makedirs(OUT, exist_ok=True); im.save(os.path.join(OUT, 'edges_' + '_'.join(name.replace(',', '').split()) + '.png'))
    return not wrong

if __name__ == '__main__':
    panel = Panel(); good = True
    try:
        to_bat(panel)
        # (a match has three innings)
        if not (through_the_field(panel) or through_the_field(panel)): print('NOTE   the cursor got a new canvas at bat: what went wrong in v1.1.3 is not tested')
        js('pitch_cnt = 2; pitting_flg = 0; "ok"')   # the pitcher waits
        for batter, lr in (('left', 2), ('right', 1)):
            js(f'for (var t = 0; t < 2; t++) for (var i = 0; i < 9; i++) bt_pd[t][i][13] = {lr}; batter_lr = {lr}; "ok"'); time.sleep(.6)
            for way in WAYS:
                js('__host.diag({cursorFront: %d}); "ok"' % way)
                for corner in ((-1, -1), (1, 1)): good &= look(panel, way, batter, *corner)
        errors = js('JSON.stringify(__rt.errors)')
        if errors != '[]': good = False; print('WRONG  errors in the page:', errors[:300])
    finally:
        panel.at(.5, .6, 0); time.sleep(.2); panel.close()
    sys.exit(0 if good else 1)
