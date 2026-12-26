#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Measurement lab: a deterministic game session in the native runtime of a debuggable build.

The stored copy of m.html on the device gets lab_early.js as its first script until the page has loaded (seeded Math.random,
no animation frames until the game has loaded); lab.js then replaces the clocks with a virtual one
(60 Hz: 17, 17, 16 ms) and runs one game step per vsync, with touches at fixed steps. Two runs of the
same build give the same pixels and matrices (see px.py). $HOUR (default 16) is the time of day for the page: the
game has four stadiums, from 5, 10, 15 and 20 o'clock. Nothing here goes into the APK.
Used by px.py and perf.py; outputs go to $LAB_OUT (default build/lab). Device: $D (default the emulator),
debug socket forwarded to $PORT. When the site has a newer game than the stored copy, the app's update
dialog can cover the page: run offline, or with the stored copy up to date."""
import atexit, json, socket, subprocess, sys, tempfile, time, os
D = os.environ.get('D', 'emulator-5554'); PORT = int(os.environ.get('PORT', '9334'))
S = os.path.dirname(os.path.abspath(__file__))
OUT = os.environ.get('LAB_OUT') or os.path.join(S, '..', '..', 'build', 'lab')
os.makedirs(OUT, exist_ok=True)
def adb(*a): return subprocess.run(['adb', '-s', D, *a], capture_output=True, text=True).stdout
def js(code):
    s = socket.create_connection(('127.0.0.1', PORT), timeout=90); s.sendall((json.dumps(code) + '\n').encode()); b = b''
    while not b.endswith(b'\n'):
        d = s.recv(1 << 20)
        if not d: break
        b += d
    r = json.loads(b)[0]
    if isinstance(r, str) and r.startswith('ERR'): raise RuntimeError(r)
    return r
def early():
    """puts lab_early.js into the stored m.html (first script) unless it is there"""
    with tempfile.NamedTemporaryFile('w', suffix='.js') as f:
        f.write(open(S + '/lab_early.js').read().replace('HOUR', str(int(os.environ.get('HOUR', '16'))))); f.flush(); os.chmod(f.name, 0o644)
        adb('push', f.name, '/data/local/tmp/lab_early.js')
    sh = ("cd files/site/game && cp /data/local/tmp/lab_early.js lab_early.js && "
          "(grep -q lab_early.js m.html || sed -i 's|<script src=\"images/three.min.js\">|<script src=\"lab_early.js\"></script><script src=\"images/three.min.js\">|' m.html) && grep -c lab_early.js m.html")
    return adb('shell', 'run-as', 'jp.dya.offline', 'sh', '-c', '"' + sh.replace('"', '\\"') + '"').strip()
def late():
    """takes it out again, as soon as the page has it: left there, every later start of a debuggable build is black for a minute"""
    adb('shell', '''run-as jp.dya.offline sh -c 'cd files/site/game && sed -i "s|<script src=\\"lab_early.js\\"></script>||" m.html; rm -f lab_early.js' ''')
def wait_title(early_ready):
    for i in range(120):
        time.sleep(1)
        adb('forward', 'tcp:%d' % PORT, 'localabstract:dyart_debug')
        try:
            if js('typeof run_mode!=="undefined" && typeof renderer!=="undefined" && ' + ('(typeof __labEarly==="undefined" ? run_mode===1 : __labEarly.loaded)' if early_ready else 'run_mode===1') + ' ? "y" : "n"') == 'y': return True
        except Exception: pass
    return False
def start(apk, extra=()):
    if apk != '-':
        r = adb('install', '-r', apk)
        if 'Success' not in r: sys.exit('install failed ' + r)
        # a first start installs the site files for this build's patches (a new patchVersion fetches them again)
        adb('shell', 'am', 'force-stop', 'jp.dya.offline')
        adb('shell', 'am', 'start', '-n', 'jp.dya.offline/.MainActivity', '--es', 'engine', 'native')
        if not wait_title(False): sys.exit('first start: title not reached')
    adb('shell', 'am', 'force-stop', 'jp.dya.offline')
    if os.environ.get('EARLY', '1') == '1':
        atexit.register(late)
        if early() != '1': sys.exit('could not add lab_early.js')
    adb('logcat', '-c')
    adb('shell', 'am', 'start', '-n', 'jp.dya.offline/.MainActivity', '--es', 'engine', 'native', *extra)
    for i in range(60):
        time.sleep(1)
        adb('forward', 'tcp:%d' % PORT, 'localabstract:dyart_debug')
        try:
            if js('typeof run_mode!=="undefined" && typeof renderer!=="undefined" && (typeof __labEarly==="undefined" ? run_mode===1 : __labEarly.loaded) ? "y" : "n"') == 'y': break
        except Exception: pass
    else: sys.exit('title not reached')
    late()
    time.sleep(3)   # images still decoding
    if os.environ.get('DIAG'): print('diag', js('JSON.stringify(__host.diag(%s))' % os.environ['DIAG']))   # debuggable builds with __host.diag
    return js(open(S + '/lab.js').read())
def run(n):
    js('__lab.run(%d)' % n)
    while True:
        time.sleep(0.5)
        if js('__lab.left') == '0': return
def stats(): return json.loads(js('JSON.stringify(__host.stats(true))'))
def state(): return js('JSON.stringify({run_mode,cmr_st,inning_rv,inning_cnt,ca:all_pitch_cnt,score_l,score_r,my_tb,pixl_rt,ball_mode,n:__lab.n,errs:__rt.errors.length,glerr:__lab.gl.getError()})')
# taps in device pixels: the emulator (1080x2400, dpr 2.625) or a 1080x2520 phone (Xperia 10 III-class, dpr 2.225)
TALL = 'emulator' not in D
TITLE, NEXT, SWAP = ((540, 1479), (921, 2415), (540, 850)) if TALL else ((540, 1418), (918, 2290), (540, 791))
def Y(y): return round(y * 1.05) if TALL else y   # in-game positions
# other screens: LAB_TAPS="x,y;x,y" (title button; the menus' next button), e.g. "540,1185;986,95" on a
# 1080x1920 tablet at density 204
if os.environ.get('LAB_TAPS'):
    TITLE, NEXT = (tuple(int(v) for v in p.split(',')) for p in os.environ['LAB_TAPS'].split(';')[:2])
def to_batting(defend=False):
    """from the title to the first pitch, all at fixed frames"""
    js('__lab.seed(777); __lab.tap(%d,%d,%d); "ok"' % (30, *TITLE)); run(200)
    menu = state()
    if defend: js('__lab.tap(__lab.n+10,%d,%d); "ok"' % SWAP); run(60)
    js('__lab.tap(__lab.n+10,%d,%d); "ok"' % NEXT); run(200)
    js('__lab.tap(__lab.n+10,%d,%d); "ok"' % NEXT); run(400)
def shot(path):
    open(path, 'wb').write(subprocess.run(['adb', '-s', D, 'exec-out', 'screencap', '-p'], capture_output=True).stdout)
