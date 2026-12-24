#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""insn.py LABEL [APK] [SCENE...]: thousand CPU instructions per frame, by thread, of the same session as px.py (SCENE bat | defend).
Same inputs and the same number of frames each time, and instructions do not depend on the clock rate, so differences
of 1 % show, also on an emulator (its CPU has the counters). The graphics driver is the emulator's: only the JS thread's
user-mode part (js:u) says something about a phone. M: frames counted (800). REC=1 also samples the JS thread
(cpuprof.py rep LABEL SO tells where)."""
import re, sys; from lab import *
label, apk = sys.argv[1], (sys.argv[2:] or ['-'])[0]; scenes = sys.argv[3:] or ['bat', 'defend']
M = int(os.environ.get('M', '800')); P = 'jp.dya.offline'
ABI = adb('shell', 'getprop', 'ro.product.cpu.abi').strip().replace('arm64-v8a', 'arm64')
adb('push', os.path.expanduser('~/Android/Sdk/ndk/30.0.16248370') + f'/simpleperf/bin/android/{ABI}/simpleperf', '/data/local/tmp/simpleperf')
def sh(c): return adb('shell', c)
def play(sc, n):
    k0 = int(js('__lab.n')) // 80
    for k in range(k0, k0 + n // 80):
        if sc == 'bat': js(f'__lab.drag(__lab.n+5,500,{Y(1500)},{500 + (k*37)%160 - 80},{Y(1500 + (k*53)%200 - 100)},8); __lab.tap(__lab.n+40,540,{Y(1100)}); "ok"')
        else: js(f'__lab.drag(__lab.n+5,540,{Y(1500)},{540 + (k*37)%200 - 100},{Y(1500 + (k*53)%200 - 100)},10); __lab.tap(__lab.n+50,540,{Y(1300)}); "ok"')
        run(80)
for i, sc in enumerate(scenes):
    if os.environ.get('REC'): sh('setprop debug.dyart.v8flags "--perf-basic-prof --perf-basic-prof-path=/data/data/%s/cache %s"' % (P, os.environ.get("V8", "")))
    start(apk if i == 0 else '-'); to_batting(sc == 'defend'); play(sc, 480)
    pid = sh('pidof ' + P).split()[0]
    p = subprocess.Popen(['adb', '-s', D, 'shell', f'cd /data/local/tmp; ./simpleperf stat --app {P} -p {pid} --per-thread -e instructions:u,instructions:k,cpu-cycles:u --duration 600 > s.txt 2>&1'])
    time.sleep(2.5); n0 = int(js('__lab.n')); play(sc, M); n = int(js('__lab.n')) - n0
    sh('pkill -INT simpleperf'); p.wait(); d = {}
    for l in sh('cat /data/local/tmp/s.txt').splitlines():
        m = re.match(r'\s*(.+?)\s+(\d+)\s+(\d+)\s+([\d,.]+)\s+(\S+)', l)
        if not m: continue
        t = 'js' if m[1].startswith('dya-js') else 'gl' if m[1].startswith('dya-comp') else 'V8 worker' if m[1].startswith('V8') else 'binder' if m[1].startswith('binder') else m[1]
        k = t + (':u' if m[5] == 'instructions:u' else ':k' if m[5] == 'instructions:k' else ':cyc'); d[k] = d.get(k, 0) + float(m[4].replace(',', '')) / n / 1000
    if not d: print(sh('tail -5 /data/local/tmp/s.txt'))
    print(label, sc, n, 'all', round(sum(v for k, v in d.items() if not k.endswith('cyc'))), ' '.join(f'{k} {v:.1f}' for k, v in sorted(d.items(), key=lambda x: -x[1])[:12]), state(), flush=True)
    if os.environ.get('REC'):
        tid = [l.split()[0] for l in sh('for t in /proc/%s/task/*; do echo "$(basename $t) $(cat $t/comm)"; done' % pid).splitlines() if 'dya-js' in l][0]
        stats(); p = subprocess.Popen(['adb', '-s', D, 'shell', f'cd /data/local/tmp; ./simpleperf record --app {P} -t {tid} -e instructions:u -c 100000 --call-graph fp --duration 600 -o p.data > r.txt 2>&1'])
        time.sleep(2.5); n0 = int(js('__lab.n')); play(sc, M); n = int(js('__lab.n')) - n0; sh('pkill -INT simpleperf'); p.wait()
        adb('pull', '/data/local/tmp/p.data', f'{OUT}/{label}_{sc}.data')
        open(f'{OUT}/{label}_{sc}.map', 'w').write(sh(f'run-as {P} cat cache/perf-{pid}.map')); json.dump({'frames': n, 'sec': n / 60}, open(f'{OUT}/{label}_{sc}.json', 'w'))
        sh("setprop debug.dyart.v8flags ''")
