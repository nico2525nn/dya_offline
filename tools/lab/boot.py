#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""boot.py LABEL [APK] [STARTS]: where the time of a start goes, also of a release build. The runtime writes its
timeline to logcat (BootTrace.java, boottrace.cc); this starts the stopped app STARTS (5) times and prints the
median of every point in ms from the system's START of the activity. "-" as APK: the installed build. D: device;
OUTLINE=1: only the main points. Wrap it in the device's lock: flock /tmp/dya-lab-$D.lock python3 tools/lab/boot.py ..."""
import collections, os, re, statistics as st, subprocess, sys, time
D = os.environ['D']; P = 'jp.dya.offline'
MAIN = re.compile(r'^(process|onCreate|onCreate done|files ready|laid out|JNI_OnLoad|V8 ready|GL ready|prelude done|js scripts done|surface|js frame 1|js frame loaded.*|first picture|loaded)$')
def adb(*a): return subprocess.run(['adb', '-s', D, *a], capture_output=True, text=True).stdout
def once():
    adb('shell', 'am', 'force-stop', P); time.sleep(1.5); adb('logcat', '-c')
    adb('shell', 'am', 'start', '-n', P + '/.MainActivity'); time.sleep(4)
    log = adb('logcat', '-d', '-v', 'monotonic', '-s', 'DYATIME:V', 'ActivityTaskManager:I', 'ActivityManager:I')
    t0 = None; seen = collections.Counter(); r = {}
    for l in log.splitlines():
        m = re.match(r'\s*(\d+\.\d+)\s+\d+\s+(\d+) . (\w+)\s*: (.*)', l)
        if not m: continue
        at, tid, tag, msg = m.groups()
        if tag != 'DYATIME':
            if 'START u0' in msg and P in msg: t0 = float(at) * 1000
            continue
        m = re.match(r'(\d+\.\d+)(?: cpu=(\d+\.\d+))?(?: on=(\d+))? (.*)', msg)
        if not m or t0 is None: continue
        ms, cpu, on, what = m.groups(); seen[what] += 1
        r[what if seen[what] == 1 else f'{what} #{seen[what]}'] = (float(ms) - t0, float(cpu) if cpu else None, tid, on)
    return r
if __name__ == '__main__':
    label, apk, n = sys.argv[1], (sys.argv[2:] or ['-'])[0], int((sys.argv[3:] or [5])[0])
    if apk != '-':
        if 'Success' not in adb('install', '-r', '-d', apk): sys.exit('install failed')
        adb('shell', 'am', 'start', '-n', P + '/.MainActivity'); time.sleep(6)
    adb('shell', 'setprop', 'log.tag.DYATIME', 'VERBOSE')
    try: runs = [once() for _ in range(n)]
    finally: adb('shell', 'setprop', 'log.tag.DYATIME', "''")
    names = [k for k in runs[0] if sum(k in r for r in runs) * 2 > n]
    med = {k: st.median(r[k][0] for r in runs if k in r) for k in names}
    cpu = {k: st.median(r[k][1] for r in runs if k in r and r[k][1] is not None) if runs[0][k][1] is not None else None for k in names}
    print(f'== {label} {D} ({n} starts)'); last = collections.defaultdict(lambda: (0, 0)); tids = {}
    for k in sorted(names, key=med.get):
        if os.environ.get('OUTLINE') and not MAIN.match(k): continue
        tid = tids.setdefault(runs[0][k][2], chr(65 + len(tids))); p = last[tid]
        c = '' if cpu[k] is None else f'{cpu[k] - p[1]:8.1f}'
        print(f'{med[k]:8.1f} {med[k] - p[0]:8.1f} {c:>8}  {"".join(r[k][3] or "-" for r in runs if k in r):{n}}  {tid} {k}'); last[tid] = (med[k], cpu[k] if cpu[k] is not None else p[1])
