#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""latency.py [SECONDS [ROUNDS]] [NAME=SWITCHES ...]: how far the bat on the screen lags behind the finger.

A virtual touch panel (the device's own `hid` command: the whole way through the kernel and Android's
input system, also on phones that refuse injected events) moves a finger up and down in a sine while the
game is at bat. The runtime of a debuggable build logs every touch sample with its hardware time, every frame
with the time the display really showed it, and what the page drew in it. The lag is the shift in time
that fits the finger's curve best to the drawn one. Each NAME=SWITCHES is measured ROUNDS times in turn, in
one session. `off` is how far the bat is from where the finger is at that moment (game px), `rms` what the
shift in time does not explain. SWITCHES is a JSON object for __host.diag (what one
sets stays for the next: name the same switches in all), plus "input" (0: moves as Android
batches them, 1: as they happen; without it as shipped) and "load" (ms of extra work per frame, a slow phone).

  D=<serial> PORT=9365 tools/lab/latency.py 6 3 'before={"input":0}' 'after={"input":1}'
  FINGER=1 ...   no virtual panel: somebody moves a real finger up and down while it measures
  STAY=1 ...     the game is at bat already
  SWING=2 ...    swings per second (1), or SWING=strokes: quick moves and stops; NOISE=.0002: the panel trembles
  SETTLE=5 ...   seconds between switching and measuring (the late start needs a few)
'{"affinity":2}' keeps the runtime on the slow cores: roughly a much slower phone"""
import json, os, random, socket, subprocess, sys, time, math, statistics as st, bisect
D = os.environ['D']; PORT = int(os.environ.get('PORT', '9365'))
HZ = float(os.environ.get('SWING', '1.0').replace('strokes', '1')); RATE = int(os.environ.get('TOUCH_MS', '4')); SETTLE = float(os.environ.get('SETTLE', '.3')); FINGER = os.environ.get('FINGER') == '1'
STROKES = os.environ.get('SWING') == 'strokes'; NOISE = float(os.environ.get('NOISE', '0'))
def adb(*a): return subprocess.run(['adb', '-s', D, *a], capture_output=True, text=True).stdout
def js(code):
    s = socket.create_connection(('127.0.0.1', PORT), timeout=40); s.sendall((json.dumps(code) + '\n').encode()); b = b''
    while not b.endswith(b'\n'):
        d = s.recv(1 << 20)
        if not d: raise RuntimeError('the app closed the debug socket')
        b += d
    r = json.loads(b)[0]
    if isinstance(r, str) and r.startswith('ERR'): raise RuntimeError(r)
    return r

def strokes(seconds):
    """-1..1 like a person aiming: quick moves (0.15 to 0.4 s, no jerk at the ends) with stops in between"""
    r = random.Random(4); moves = []; t = .2; at = 0
    while t < seconds:
        d = r.uniform(.15, .4); to = r.uniform(.3, 1) * (-1 if at > 0 else 1); moves.append((t, d, at, to)); at = to; t += d + r.choice([0, .1, .3])
    def path(t):
        y = 0
        for t0, d, a, b in moves:
            if t < t0: break
            u = min(1, (t - t0) / d); y = a + (b - a) * u**3 * (10 - 15 * u + 6 * u * u)
        return y
    return path

class Panel:
    """a single-touch screen; coordinates 0..1 of the display"""
    MAX = 16383
    DESC = [0x05,0x0d,0x09,0x04,0xa1,0x01,0x09,0x22,0xa1,0x02,0x09,0x42,0x15,0,0x25,1,0x75,1,0x95,1,0x81,2,0x09,0x32,0x81,2,
            0x95,6,0x81,3,0x05,1,0x09,0x30,0x26,0xff,0x3f,0x75,16,0x95,1,0x81,2,0x09,0x31,0x81,2,0xc0,0xc0]
    def __init__(self):
        self.p = subprocess.Popen(['adb', '-s', D, 'shell', 'hid -'], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, text=True)
        self.send(command='register', name='dya lab touch panel', vid=0x1d6b, pid=0x0104, bus='usb', descriptor=self.DESC); time.sleep(2)
    def send(self, **k): self.p.stdin.write(json.dumps({'id': 1, **k}) + '\n'); self.p.stdin.flush()
    def at(self, x, y, down=1):
        X, Y = int(x * self.MAX), int(y * self.MAX)
        self.send(command='report', report=[3 * down, X & 255, X >> 8, Y & 255, Y >> 8])
    def delay(self, ms): self.send(command='delay', duration=ms)
    def tap(self, x, y): self.at(x, y); self.delay(60); self.at(x, y, 0)
    def swing(self, seconds, x=.5, y=.62, amp=.035):
        path = strokes(seconds) if STROKES else lambda t: math.sin(2 * math.pi * HZ * t)
        for i in range(int(seconds * 1000 / RATE)):
            self.at(x, y + amp * path(i * RATE / 1000) + random.gauss(0, NOISE)); self.delay(RATE)
    def close(self): self.p.stdin.close(); self.p.terminate()

HOOK = '''(function(){ if (G.__lat) return "ok"; var L = G.__lat = {log: [], ts: 0, y: null}, f = __rt.frame, c = G.__cursor;
  if (c) G.__cursor = function (on) { c(on); if (on) L.y = bat_y; };   // where the cursor is drawn, which is not where the game has it
  window.addEventListener("touchmove", function (e) { L.ts = e.timeStamp; }, true);
  __rt.frame = function (t) { var r = f(t); if (L.load) for (var e = performance.now() + L.load; performance.now() < e;); L.log.push([t, L.y === null ? bat_y : L.y, L.ts]); L.y = null; return r; };
  return "ok"; })()'''.replace('G.', 'globalThis.')

def fit(show, finger, lo=-20, hi=250 if HZ <= 1 else 400 / HZ):
    """(lag ms, rms of what is left in px of the drawn curve): least squares over lag, scale and offset"""
    T = [f[0] for f in finger]; F = [f[1] for f in finger]
    def at(t):
        i = bisect.bisect_right(T, t)
        if i == 0 or i == len(T): return None
        a, b = T[i-1], T[i]
        return None if b - a > 60 else F[i-1] + (F[i] - F[i-1]) * (t - a) / (b - a)
    def err(L):
        P = [(at(p - L), y) for p, y in show]; P = [q for q in P if q[0] is not None]; n = len(P)
        if n < 25: return 1e9
        mx = sum(q[0] for q in P) / n; my = sum(q[1] for q in P) / n
        sxx = sum((q[0]-mx)**2 for q in P); sxy = sum((q[0]-mx)*(q[1]-my) for q in P); syy = sum((q[1]-my)**2 for q in P)
        return math.sqrt(max(0, syy - sxy*sxy/sxx) / n) if sxx and syy > n else 1e9   # the bat has to move
    best = min(range(lo, int(hi), 4), key=err)
    fine = min((best + d / 4 for d in range(-20, 21)), key=err)
    return fine, err(fine), err(0)

def measure(seconds, panel):
    js('//touchlog on'); js('__lat.log.length = 0; __host.frames(); "ok"')
    t0 = time.time()
    if panel: panel.swing(seconds + .3)
    time.sleep(max(0, seconds - (time.time() - t0)))
    page, frames = json.loads(js('JSON.stringify([__lat.log.splice(0), __host.frames()])')); time.sleep(.4)
    touch = json.loads(js('//touchlog'))
    fr = [frames[i:i+5] for i in range(0, len(frames), 5)]
    n = min(len(fr), len(page)); fr = fr[-n:]; page = page[-n:]   # one entry each per frame
    zero = st.median(f[0] - p[0] for f, p in zip(fr, page))
    assert all(abs(f[0] - p[0] - zero) < 1 for f, p in zip(fr, page)), 'frame logs do not match'
    finger = sorted({(t[0], t[3]) for t in touch if t[4] in (0, 2)})
    shown = [(f, p) for f, p in zip(fr, page) if f[2] > 0 and f[4] > 0][8:]
    if len(shown) < 40 or len(finger) < 40: return {'n': len(shown), 'touch': len(finger), 'submitted': sum(f[2] > 0 for f in fr)}
    # second by second: the game puts the bat back between batters, which fits no lag
    parts = [shown[i:i+60] for i in range(0, len(shown) - 40, 60)]
    fits = [x for x in (fit([(f[4], p[1]) for f, p in part], finger) for part in parts) if x[1] < 4]
    if not fits: return {'n': len(shown), 'nofit': len(parts)}
    lag = st.median(x[0] for x in fits); rms = st.median(x[1] for x in fits); off = st.median(x[2] for x in fits)
    span = [f[4] - f[1] for f, p in shown]
    gaps = [b[0][4] - a[0][4] for a, b in zip(shown, shown[1:])]
    return {'n': len(shown), 'lag': lag, 'rms': rms, 'off': off,
            'age': st.median(f[1] - (p[2] + zero) for f, p in shown),        # finger sample used -> frame start
            'start': st.median(f[1] - f[0] for f, p in shown),               # vsync -> frame start
            'work': st.median(f[2] - f[1] for f, p in shown),                # frame start -> submitted
            'ready': st.median([f[3] - f[0] for f, p in shown if f[3] > 0] or [0]),   # vsync -> GPU done (SurfaceControl only)
            'queue': st.median(f[4] - f[2] for f, p in shown),               # submitted -> on the display
            'shown95': sorted(span)[int(len(span) * .95)], 'interval': st.mean(gaps), 'late%': 100 * sum(g > 1.25 * st.median(gaps) for g in gaps) / len(gaps),
            'heard': st.median(t[1] - t[0] for t in touch), 'vsync': min(b[0] - a[0] for a, b in zip(fr, fr[1:]))}

def only_the_game():
    """Before any tap at fixed coordinates: the game must be on top. Play Protect asks to send an app it does not know to
    Google (never: "送信しない"), the game offers a newer version (later: "あとで"); with anything else on top, stop."""
    import re
    for _ in range(6):
        adb('shell', 'rm -f /data/local/tmp/ui.xml; uiautomator dump /data/local/tmp/ui.xml'); ui = adb('shell', 'cat', '/data/local/tmp/ui.xml')
        m = re.search(r'text="(送信しない|あとで)"[^>]*bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"', ui)
        if m:
            print('dialog:', m[1], file=sys.stderr); x0, y0, x1, y1 = map(int, m.groups()[1:])
            adb('shell', 'input', 'tap', str((x0 + x1) // 2), str((y0 + y1) // 2)); time.sleep(1); continue
        top = adb('shell', 'dumpsys window | grep mCurrentFocus')
        if 'jp.dya.offline/' in top: return
        time.sleep(1)
    sys.exit('not the game on top: ' + top.strip()[-150:])
def to_bat(panel):
    adb('shell', 'am', 'force-stop', 'jp.dya.offline'); adb('shell', 'am', 'start', '-n', 'jp.dya.offline/.MainActivity')
    for _ in range(40):
        time.sleep(1); adb('forward', f'tcp:{PORT}', 'localabstract:dyart_debug')
        try:
            if js('typeof run_mode!=="undefined" && run_mode===1 ? "y" : "n"') == 'y': break
        except (OSError, RuntimeError): pass
    else: sys.exit('title not reached')
    time.sleep(3); only_the_game()
    w, h = (int(v) for v in adb('shell', 'wm', 'size').split()[-1].split('x'))
    pts = os.environ.get('LAB_TAPS', '540,1479;921,2415;921,2415')   # device px: title button, next, next
    for p in pts.split(';'):
        x, y = (int(v) for v in p.split(',')); panel.tap(x / w, y / h); time.sleep(4)

if __name__ == '__main__':
    nums = [a for a in sys.argv[1:] if a.replace('.', '').isdigit()]; variants = [a.split('=', 1) for a in sys.argv[1:] if '=' in a] or [['now', '{}']]
    seconds = float(nums[0]) if nums else 6; rounds = int(nums[1]) if len(nums) > 1 else 2
    panel = None if FINGER else Panel()
    try:
        if os.environ.get('STAY') != '1': to_bat(panel)
        js(HOOK); js('__host.diag({frameLog: true}); "ok"')
        print('state', js('JSON.stringify({run_mode, cmr_st, bat_y, str_y1, str_y2, errors: __rt.errors.length})'))
        all_ = {}
        for r in range(rounds):
            for name, sw in (variants if r % 2 == 0 else variants[::-1]):
                sw = json.loads(sw); inp = sw.pop('input', None); js('__lat.load = %g; "ok"' % sw.pop('load', 0))
                if inp is not None: js(f'//input {inp}')
                if sw: js('__host.diag(%s); "ok"' % json.dumps(sw))
                time.sleep(SETTLE); m = measure(seconds, panel); all_.setdefault(name, []).append(m)
                print(f'{name:14}', ' '.join(f'{k}={v:.1f}' if isinstance(v, float) else f'{k}={v}' for k, v in m.items()), '|', js('__host.late()'), flush=True)
        for name, ms in all_.items():
            ok = [m for m in ms if 'lag' in m]
            if ok: print(f"== {name}: finger -> display {st.median(m['lag'] for m in ok):.1f} ms ({min(m['lag'] for m in ok):.1f}..{max(m['lag'] for m in ok):.1f}, {len(ok)} runs)")
    finally:
        if panel: panel.at(.5, .62, 0); time.sleep(.3); panel.close()
