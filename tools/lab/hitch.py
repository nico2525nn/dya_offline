#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""hitch.py LABEL [APK] [SCENE...]: the longest frames of the session px.py plays (SCENE bat | defend): ms of the JS thread from the
start of each step to its end. The same step does the same work in every build and run, so what is slow twice at the same step is
no accident. M: steps (1600). -> hitch_LABEL_SCENE.json"""
import statistics as st, sys; from lab import *
label, apk = sys.argv[1], (sys.argv[2:] or ['-'])[0]; scenes = sys.argv[3:] or ['bat', 'defend']; M = int(os.environ.get('M', '1600'))
for i, sc in enumerate(scenes):
    start(apk if i == 0 else '-')
    js('''(function () { var L = __lab, R = __rt, f = L.o.frame, now = L.o.now; L.ms = [];
      L.o.frame = function (t) { var a = now(); f(t); L.ms.push(now() - a); }; return "ok"; })()''')
    to_batting(sc == 'defend')
    for k in range(M // 80):
        if sc == 'bat': js(f'__lab.drag(__lab.n+5,500,{Y(1500)},{500 + (k*37)%160 - 80},{Y(1500 + (k*53)%200 - 100)},8); __lab.tap(__lab.n+40,540,{Y(1100)}); "ok"')
        else: js(f'__lab.drag(__lab.n+5,540,{Y(1500)},{540 + (k*37)%200 - 100},{Y(1500 + (k*53)%200 - 100)},10); __lab.tap(__lab.n+50,540,{Y(1300)}); "ok"')
        run(80)
    ms = json.loads(js('JSON.stringify(__lab.ms.map(function (x) { return Math.round(x * 100) / 100; }))')); json.dump(ms, open(f'{OUT}/hitch_{label}_{sc}.json', 'w'))
    p = sorted(ms); q = lambda x: p[min(len(p) - 1, int(len(p) * x))]
    print(f'{label} {sc} {len(ms)} steps: median {st.median(ms):.2f} mean {st.mean(ms):.2f} p95 {q(.95):.2f} p99 {q(.99):.2f} max {p[-1]:.1f}; over 8 ms {sum(x > 8 for x in ms)}, over 16 ms {sum(x > 16 for x in ms)};',
          'longest', ' '.join(f'{n + 1}:{x:.0f}' for n, x in sorted(enumerate(ms), key=lambda z: -z[1])[:14]), flush=True)
