# SPDX-License-Identifier: GPL-3.0-or-later
import json, sys, os, re
S = os.path.dirname(os.path.abspath(__file__))
OUT = os.environ.get('LAB_OUT') or os.path.join(S, '..', '..', 'build', 'lab')
for f in sys.argv[1:]:
    r = json.load(open(f'{OUT}/perf_{f}.json'))
    out = [f]
    if 'cpu' in r:
        c = r['cpu']; out.append(f"cpuJs {c['cpuJs']:.2f} ms/frame, cpuFrame {c['cpuFrame']:.2f}, composite {c['cpuComposite']:.2f}")
    if 'prof' in r:
        p = r['prof']['prof']; n = r['prof']['frames']
        m = re.search(r'samples (\d+) over ([\d.]+) ms', p); per = float(m.group(2)) / int(m.group(1))   # ms per sample
        sc = dict((k, int(v)) for v, k in re.findall(r'#script\t(\d+)\t(.*)', p))
        if not sc:   # older builds list functions only (the top 60): totals from those
            for v, name in re.findall(r'^(\d+)\t(.*)$', p, re.M):
                k = name.rsplit(' ', 1)[-1].rsplit(':', 1)[0] or '(native)'
                if name.startswith('('): k = name.split(' ')[0]
                sc[k] = sc.get(k, 0) + int(v)
            out.append('(no totals by script in this build: from its top 60 functions)')
        js_ = sum(v for k, v in sc.items() if k.endswith('.js') or k.startswith('m.html') or k in ('(garbage collector)', '(program)', '(anonymous)'))
        js_ -= sc.get('debug-eval', 0) + sc.get('lab_early.js', 0)
        out.append('JS self ' + f"{js_ * per / n:.3f} ms/frame: " + ', '.join(f"{k} {v * per / n:.3f}" for k, v in sorted(sc.items(), key=lambda x: -x[1]) if k not in ('(idle)', '(root)')))
        top = re.findall(r'^(\d+)\t(.*)$', p, re.M)
        out.append('top: ' + ', '.join(f"{name} {int(v) * per / n:.3f}" for v, name in top[1:16]))
    print('\n  '.join(out))
