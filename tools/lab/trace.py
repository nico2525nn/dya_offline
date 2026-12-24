#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""trace.py [SECONDS] [NAME=SWITCHES ...]: the way of the finger and the way of the bat cursor on the screen, laid over
each other. latency.py gives one number for a smooth machine movement; this looks at the shape, with a finger like a
person's: aiming moves in two dimensions, stops, a trembling hand, a panel's noise.

  delay    ms since the finger was where the cursor is shown, mean of all pictures while it moves; and the worst
  held     the same until the next picture: what an eye sees on average
  lag      ms the cursor's way has to be moved to lie on the finger's (scale fixed, nothing left out)
  off      game px between the two then (rms), worst: the largest
  tremble  what the cursor shakes from frame to frame more than the finger did (rms of the second difference, game px);
           0 when the cursor is drawn where the finger was

  FINGER=1 records a real finger (move it freely while it measures); the movement is saved to $LAB_OUT/finger_NAME.json
  REPLAY=file moves the panel along such a recording. Each run leaves $LAB_OUT/trace_NAME.json and .png.
Otherwise as latency.py (D, PORT, LAB_TAPS, STAY)."""
import bisect, json, math, os, random, statistics as st, sys, time
import latency
from latency import Panel, js, to_bat, FINGER, D
OUT = os.environ.get('LAB_OUT') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'lab')
RATE = int(os.environ.get('TOUCH_MS', '8')); REPLAY = os.environ.get('REPLAY')
SCAN = 7.7 if D.startswith('QV') else 16   # ms from the first line of a refresh to the last
HOOK = '''(function(){ var G = globalThis; if (G.__tr) return "ok"; var L = G.__tr = {log: []}, f = __rt.frame;
  __rt.frame = function (t) { var r = f(t); L.log.push([t, bat_x, bat_y]); return r; };
  return "ok"; })()'''

def human(seconds, w, h, seed=5):
    """device px relative to the middle, every RATE ms: one quick aiming move after the other, inside the bat's zone"""
    r = random.Random(seed); k = [(0, 0, 0)]; t = .03
    while t < seconds:
        while True:
            x, y = (r.uniform(-.075, .075) * w for _ in 'xy')
            if math.dist((x, y), k[-1][1:]) > .06 * w: break
        t += r.uniform(.12, .22); k.append((t, x, y))
        if r.random() < .3: t += r.uniform(.03, .08); k.append((t, x, y))
    out = []; i = 1; css = w / 400
    for n in range(int(seconds * 1000 / RATE)):
        t = n * RATE / 1000
        while i + 1 < len(k) and k[i][0] < t: i += 1
        a, b = k[i - 1], k[i]; u = max(0, min(1, (t - a[0]) / (b[0] - a[0]))); u = u**3 * (10 - 15 * u + 6 * u * u)
        out.append(tuple(a[j] + (b[j] - a[j]) * u + css * (.2 * math.sin(2 * math.pi * (9 + j) * t) + r.gauss(0, .15)) for j in (1, 2)))
    return out

def run(name, seconds, panel, size):
    w, h = size
    js('//touchlog on'); js('__tr.log.length = 0; __host.frames(); __host.cursorLog && __host.cursorLog(); "ok"')
    if panel:
        way = [tuple(p) for p in json.load(open(REPLAY))] if REPLAY else human(seconds, w, h)
        for x, y in way: panel.at(.5 + x / w, .55 + y / h); panel.delay(RATE)
        time.sleep(len(way) * RATE / 1000 + .3)
    else: print('move the finger now'); time.sleep(seconds)
    page, frames, scale = json.loads(js('JSON.stringify([__tr.log.splice(0), __host.frames(), 1 / devicePixelRatio / lt / ltl / 2])')); time.sleep(.3)
    touch = json.loads(js('//touchlog'))
    bad = json.loads(js('JSON.stringify(__rt.errors.slice(0, 2))'))
    if bad: sys.exit('errors in the page: ' + str(bad)[:300])
    fr = [frames[i:i + 5] for i in range(0, len(frames), 5)]; n = min(len(fr), len(page)); fr, page = fr[-n:], page[-n:]
    finger = sorted({(t[0], t[2] * scale, t[3] * scale) for t in touch if t[4] in (0, 2)})
    cur = [(f[4], p[1], p[2]) for f, p in zip(fr, page) if f[4] > 0 and p[1] >= 0]   # drawn with the frame
    own, asked, *moved = json.loads(js('JSON.stringify(__host.cursorLog ? __host.cursorLog() : [[], []])')); moved = moved[0] if moved else []
    if own:   # drawn into the buffer the panel is refreshed from: what was there when the refresh came to that line
        own = [own[i:i + 4] for i in range(0, len(own), 4)]; T = [o[0] for o in own]; lit = []
        shown = sorted({round(t, 1) for t in [f[4] for f in fr] + asked if t > 0})   # a refresh may carry both
        for p in shown:
            i = bisect.bisect_right(T, p + SCAN / 2) - 1
            if i >= 0: lit.append((p + SCAN / 2, own[i][1] * 2 * scale, own[i][2] * 2 * scale))
        if moved:   # on a layer that is moved: the last place a refresh took, by its present fence
            at = {round(moved[i], 1): (moved[i + 1], moved[i + 2]) for i in range(0, len(moved), 3)}
            lit = [(p + SCAN / 2, x * 2 * scale, y * 2 * scale) for p, (x, y) in sorted(at.items())]
        cur = lit; took = sorted(o[3] for o in own); seen = {round(t[0], 2): t[1] for t in touch}
        print(f'{D[:4]} {name:12} {len(own)} times drawn, each {st.mean(took):.2f} ms (longest {took[-1]:.2f})', f'reports reach the app after {st.mean(t[1] - t[0] for t in touch):.1f} ms')
    gap = [b[4] - a[4] for a, b in zip(fr, fr[1:]) if a[4] > 0 and b[4] > 0]
    print(f'{D[:4]} {name:12} the scene: a picture every {st.mean(gap):.2f} ms, {100 * sum(g > 1.25 * st.median(gap) for g in gap) / len(gap):.0f}% late, vsync to screen {st.median(f[4] - f[0] for f in fr if f[4] > 0):.1f} ms')
    json.dump({'finger': finger, 'cursor': cur}, open(f'{OUT}/trace_{D[:4]}_{name}.json', 'w'))
    if not panel:
        ratio = 1 / scale; x0, y0 = finger[0][1:]; t = finger[0][0]; way = []; i = 0
        while t < finger[-1][0]:
            while finger[i + 1][0] < t: i += 1
            way.append((finger[i][1] - x0, finger[i][2] - y0)); t += RATE
        json.dump([(x * ratio, y * ratio) for x, y in way], open(f'{OUT}/finger_{D[:4]}_{name}.json', 'w'))
    return look(name, finger, cur)

def look(name, finger, cur):
    T = [f[0] for f in finger]
    def at(t):
        i = bisect.bisect_right(T, t)
        if i == 0 or i == len(T): return None
        a, b = finger[i - 1], finger[i]; u = (t - a[0]) / (b[0] - a[0])   # a panel is silent while the finger rests
        return (a[1] + (b[1] - a[1]) * u, a[2] + (b[2] - a[2]) * u)
    # the bat starts anywhere, and is put back between batters: an offset for each stretch of a second
    def parts():
        p = [cur[0]]
        for c in cur[1:]:
            if c[0] - p[-1][0] > 200 or len(p) >= 400: yield p; p = []
            p.append(c)
        yield p
    P = [p for p in parts() if len(p) > 20]
    def rest(lag, p):
        q = [(c, at(c[0] - lag)) for c in p]; q = [(c, f) for c, f in q if f]
        if len(q) < 15: return []
        ox, oy = st.median(c[1] - f[0] for c, f in q), st.median(c[2] - f[1] for c, f in q)
        return [(c, (f[0] + ox, f[1] + oy)) for c, f in q]
    def err(lag):
        d = [math.dist(c[1:3], f) ** 2 for p in P for c, f in rest(lag, p)]; return math.sqrt(sum(d) / max(1, len(d))) if len(d) > 25 else 1e9
    lag = min(range(-40, 200, 2), key=err); R = [rest(lag, p) for p in P]
    if err(lag) > 4: print(f'{D[:4]} {name:12} not usable: the game itself moved the bat (another batter)', flush=True); return None
    # picture by picture: how long ago the finger was at the place the cursor is shown at, while it moves
    late = []; held = []; nxt = {a[0]: b[0] for a, b in zip(cur, cur[1:])}
    for r in R:
        ox, oy = r[0][1][0] - at(r[0][0][0] - lag)[0], r[0][1][1] - at(r[0][0][0] - lag)[1]
        for c, f in r:
            p = c[1] - ox, c[2] - oy; way = [(L, at(c[0] - L)) for L in range(-20, lag + 60)]; way = [(math.dist(p, q), L) for L, q in way if q]
            a, b = at(c[0] - lag - 8), at(c[0] - lag + 8)
            if a and b and way and math.dist(a, b) / 16 > .1: near = min(way)[0]; late.append(st.mean(L for e, L in way if e <= near + .15)); held.append((late[-1], nxt.get(c[0], c[0] + 8) - c[0]))
    def shake(get):
        s = [math.hypot(*(get(a)[j] - 2 * get(b)[j] + get(c)[j] for j in (0, 1))) ** 2 for r in R for a, b, c in zip(r, r[1:], r[2:])]
        return math.sqrt(sum(s) / len(s))
    extra = shake(lambda e: (e[0][1] - e[1][0], e[0][2] - e[1][1]))
    res = {'n': len(cur), 'delay': st.mean(late), 'held': sum((l + h / 2) * h for l, h in held) / sum(h for l, h in held), 'worst delay': max(late), 'lag': lag, 'off': err(lag), 'worst': max(math.dist(c[1:3], f) for r in R for c, f in r), 'tremble': extra,
           'finger itself': shake(lambda e: e[1]), 'cursor': shake(lambda e: e[0][1:3])}
    print(f'{D[:4]} {name:12}', ' '.join(f'{k}={v:.2f}' if isinstance(v, float) else f'{k}={v}' for k, v in res.items()), flush=True)
    try: draw(name, R, res)
    except ImportError: pass
    return res

def draw(name, R, res):
    from PIL import Image, ImageDraw
    im = Image.new('RGB', (1500, 900), 'white'); d = ImageDraw.Draw(im); r = [e for p in R for e in p][:600]
    t0 = r[0][0][0]; X = lambda t: 40 + (t - t0) / (r[-1][0][0] - t0) * 1420
    for j, top in ((1, 40), (2, 470)):
        v = [e[0][j] for e in r] + [e[1][j - 1] for e in r]; lo, hi = min(v), max(v); Y = lambda q: top + 380 - (q - lo) / (hi - lo + 1e-9) * 370
        d.line([(X(e[0][0]), Y(e[1][j - 1])) for e in r], fill=(40, 90, 220), width=4); d.line([(X(e[0][0]), Y(e[0][j])) for e in r], fill=(220, 40, 30), width=2)
    d.text((40, 10), f"{D[:4]} {name}  blue: finger, moved by {res['lag']} ms  red: cursor on the screen  (x above, y below, {(r[-1][0][0] - t0) / 1000:.1f} s)", fill='black')
    im.save(f'{OUT}/trace_{D[:4]}_{name}.png')

if __name__ == '__main__':
    nums = [a for a in sys.argv[1:] if a.replace('.', '').isdigit()]; seconds = float(nums[0]) if nums else 1
    variants = [a.split('=', 1) for a in sys.argv[1:] if '=' in a] or [['now', '{}']]
    size = [int(v) for v in latency.adb('shell', 'wm', 'size').split()[-1].split('x')]
    panel = None if FINGER else Panel()
    try:
        if os.environ.get('STAY') != '1': to_bat(panel)
        js(HOOK); js('__host.diag({frameLog: true}); "ok"')
        for name, sw in variants:
            if json.loads(sw): js('__host.diag(%s); "ok"' % sw)
            time.sleep(1.5); run(name, seconds, panel, size)
    finally:
        if panel: panel.at(.5, .55, 0); time.sleep(.3); panel.close()
