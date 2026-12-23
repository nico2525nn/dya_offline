#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""bench.py LABEL [APK] [STARTS]: what a build costs in real time on a device (D, PORT, LAB_TAPS as for
latency.py), as JSON lines into $LAB_OUT/bench.jsonl. APK "-" or none: the installed build. One device, one
measurement at a time: flock /tmp/dya-lab-$D.lock python3 tools/lab/bench.py ...
A build without the debug channel (a release; the real numbers, a debuggable app's Java and JNI are slower) is
driven blindly by taps and gives start (ActivityTaskManager's "Fully drawn"/displayed), cpu and pss only.
  start   s from the launch of a stopped app to the title, everything loaded (median of STARTS, 3)
  load    s of it the page's own loading took
  cpu     ms of CPU per second of the whole process at bat, untouched, over 20 s; by thread
  frame   ms of CPU of the JS thread per drawn frame; late: % of drawn frames over 12 ms
  gpu     % the GPU was busy (Mali on MediaTek, Adreno)
  pss     MB, with its parts"""
import json, os, re, statistics as st, subprocess, sys, time
sys.argv, args = sys.argv[:1], sys.argv[1:]
from latency import adb, js, only_the_game, D, PORT
OUT = os.environ.get('LAB_OUT') or os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'build', 'lab')
P = 'jp.dya.offline'
def sh(c): return subprocess.run(['adb', '-s', D, 'shell', c], capture_output=True, text=True).stdout
def launch():
    adb('shell', 'am', 'force-stop', P); time.sleep(1.5); adb('forward', f'tcp:{PORT}', 'localabstract:dyart_debug')
    t0 = time.time(); adb('shell', 'am', 'start', '-n', P + '/.MainActivity', '--es', 'engine', 'native')
    while time.time() - t0 < 90:
        try:
            r = js('typeof run_mode!=="undefined" && run_mode===1 && gldt>=gldt_mx ? ""+performance.now() : "n"')
            if r != 'n': return time.time() - t0, float(r) / 1000
        except (OSError, RuntimeError): pass
        time.sleep(.03)
    sys.exit('title not reached')
def threads():
    pid = sh('pidof ' + P).split()[0]; d = {}
    for l in sh('for t in /proc/%s/task/*; do echo "$(cat $t/comm)|$(sed "s/.*) //" $t/stat | cut -d" " -f12,13)"; done' % pid).splitlines():
        if '|' not in l: continue
        name, t = l.rsplit('|', 1)
        name = 'V8 worker' if name.startswith('V8 ') else 'binder' if name.startswith('binder') else name
        d[name] = d.get(name, 0) + sum(map(int, t.split())) * 10
    return d
def gpu():
    m = re.search(r'ACTIVE=(\d+)', sh('cat /proc/mtk_mali/utilization 2>/dev/null'))
    if m: return int(m.group(1))
    m = re.search(r'(\d+)', sh('cat /sys/class/kgsl/kgsl-3d0/gpu_busy_percentage 2>/dev/null')); return int(m.group(1)) if m else None
def debuggable(): return 'DEBUGGABLE' in sh('dumpsys package %s | grep -m1 -i flags=' % P)
def to_bat(blind=False):
    time.sleep(2)
    only_the_game()
    for p in os.environ.get('LAB_TAPS', '540,1479;921,2415;921,2415').split(';'):
        adb('shell', 'input', 'tap', *p.split(',')); time.sleep(3)
    if blind: time.sleep(8); return
    for _ in range(40):
        if js('""+(run_mode===10 && cmr_st===0)') == 'true': return
        time.sleep(.5)
    sys.exit('not at bat')
def launch_blind():
    """a release build: ms until its first frame (am start -W)"""
    adb('shell', 'am', 'force-stop', P); time.sleep(1.5)
    r = re.search(r'TotalTime: (\d+)', adb('shell', 'am', 'start', '-W', '-n', P + '/.MainActivity')); time.sleep(4)
    return int(r.group(1)) / 1000 if r else 0, 0
if __name__ == '__main__':
    r = {'label': args[0]}
    if len(args) > 1 and args[1] != '-' and 'Success' not in adb('install', '-r', '-d', args[1]): sys.exit('install failed (another version code? uninstalling loses the game files)')
    dbg = debuggable(); r['debuggable'] = dbg; go = launch if dbg else launch_blind
    if len(args) > 1: go(); time.sleep(3)
    s = [go() for _ in range(int(args[2]) if len(args) > 2 else 3)]
    r['start'] = round(st.median(x[0] for x in s), 2)
    if dbg: r['load'] = round(st.median(x[1] for x in s), 2)
    to_bat(not dbg); time.sleep(4)
    a, t0 = threads(), time.time()
    if dbg: js('__host.stats(true); "ok"')
    g = []
    while time.time() - t0 < 20: g.append(gpu()); time.sleep(1)
    b, t = threads(), time.time() - t0
    if dbg: h = json.loads(js('JSON.stringify(__host.stats(true))'))
    d = {k: round((v - a.get(k, 0)) / t, 1) for k, v in b.items()}
    r['cpu'] = round(sum(d.values())); r['threads'] = {k: v for k, v in sorted(d.items(), key=lambda x: -x[1]) if v >= 2}
    if dbg: r['fps'] = round(h['renderFrames'] / t, 1); r['frame'] = round(h['cpuRender'] / max(1, h['renderFrames']), 2); r['late%'] = round(100 * h['slow12'] / max(1, h['renderFrames']), 1)
    if g[0] is not None: r['gpu'] = round(st.mean(g), 1)
    m = sh('dumpsys meminfo ' + P); f = lambda k: round(int(re.search(k + r':\s+(\d+)', m).group(1)) / 1024)
    r['pss'] = {k: f(v) for k, v in (('total', 'TOTAL PSS'), ('native', 'Native Heap'), ('graphics', 'Graphics'), ('code', 'Code'), ('java', 'Java Heap'), ('other', 'Private Other'))}
    os.makedirs(OUT, exist_ok=True); open(OUT + '/bench.jsonl', 'a').write(json.dumps(r) + '\n'); print(json.dumps(r))
