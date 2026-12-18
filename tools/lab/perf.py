# SPDX-License-Identifier: GPL-3.0-or-later
"""perf.py APK LABEL SCENE MODE...: MODE cpu | prof | count; same inputs as px.py -> perf_LABEL_SCENE.json"""
import sys; from lab import *
apk, label, sc = sys.argv[1:4]; modes = sys.argv[4:] or ['cpu']
W = int(os.environ.get('WARM', '400')); M = int(os.environ.get('M', '1200'))
res = {}
def play(n):
    k0 = int(js('__lab.n')) // 80
    for k in range(k0, k0 + n // 80):
        if sc == 'bat': js(f'__lab.drag(__lab.n+5,500,{Y(1500)},{500 + (k*37)%160 - 80},{Y(1500 + (k*53)%200 - 100)},8); __lab.tap(__lab.n+40,540,{Y(1100)}); "ok"')
        else: js(f'__lab.drag(__lab.n+5,540,{Y(1500)},{540 + (k*37)%200 - 100},{Y(1500 + (k*53)%200 - 100)},10); __lab.tap(__lab.n+50,540,{Y(1300)}); "ok"')
        run(80)
first = True
for mode in modes:
    start(apk if first else '-'); first = False
    to_batting(sc == 'defend'); play(W)
    if mode == 'count': js('__lab.count(); "ok"')
    if mode == 'prof': js('__host.profStart(); "ok"')
    def threads():
        pid = adb('shell', 'pidof', 'jp.dya.offline').split()[0]
        out = adb('shell', 'for t in /proc/%s/task/*; do echo "$(cat $t/comm)|$(sed "s/.*) //" $t/stat | cut -d" " -f12,13)"; done' % pid)
        d = {}
        for l in out.splitlines():
            if '|' not in l: continue
            name, ts = l.rsplit('|', 1); u, s_ = ts.split()
            name = 'V8 worker' if name.startswith('V8 ') else ('binder' if name.startswith('binder') else name)
            d[name] = d.get(name, 0) + (int(u) + int(s_)) * 10   # ms (USER_HZ 100)
        return d
    s0 = stats(); t0 = threads()
    n0 = int(js('__lab.n'))
    play(M)
    n = int(js('__lab.n')) - n0
    st = stats(); t1 = threads()
    r = {'frames': n, 'state': state()}
    r['threads'] = {k: (t1.get(k, 0) - t0.get(k, 0)) / n for k in t1 if t1.get(k, 0) - t0.get(k, 0) > 0}
    if 'gcMinor' in st:   # builds before these counters have none
        r['gc'] = {'allocKB/frame': (st.get('heapAllocated', 0) - s0.get('heapAllocated', 0)) / n / 1024, 'minor/frame': st['gcMinor'] / n,
                   'major': st['gcMajor'], 'gcMs/frame': st['gcMs'] / n, 'heapMB': st['heapUsed'] / 1048576}
    if mode == 'cpu':
        r.update({k: st[k] / n for k in ('cpuJs', 'cpuFrame', 'cpuComposite', 'cpuMicro')}); r['statsFrames'] = st['frames']
    if mode == 'prof': r['prof'] = js('__host.profStop(120)')
    if mode == 'count':
        c = json.loads(js('JSON.stringify(__lab.calls)')); r['calls'] = {k: v / n for k, v in sorted(c.items(), key=lambda x: -x[1])}
    res[mode] = r
    print(mode, json.dumps(r)[:600], flush=True)
json.dump(res, open(f'{OUT}/perf_{label}_{sc}.json', 'w'))
