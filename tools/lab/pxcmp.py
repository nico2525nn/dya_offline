# SPDX-License-Identifier: GPL-3.0-or-later
import json, sys, os
S = os.path.dirname(os.path.abspath(__file__))
OUT = os.environ.get('LAB_OUT') or os.path.join(S, '..', '..', 'build', 'lab')
a, b = (json.load(open(f'{OUT}/px_{l}.json')) for l in sys.argv[1:3])
def parts(h):
    n, v = h.split('=', 1); v = v.split(':')
    return n, v
for sc in a:
    if sc not in b: continue
    x, y = [parts(h) for h in a[sc]['hashes']], [parts(h) for h in b[sc]['hashes']]
    dif = lambda k: [p[0] for p, q in zip(x, y) if (p[1][k:k+1] if k < 2 else p[1][2:]) != (q[1][k:k+1] if k < 2 else q[1][2:])]
    dg, d2, dm = dif(0), dif(1), dif(2)
    print(f"{sc}: {len(x)}/{len(y)} frames; WebGL differs in {len(dg)} {dg[:6]}; 2D differs in {len(d2)} {d2[:6]}; matrices differ in {len(dm)} {dm[:6]}; "
          f"distinct frames {len(set(tuple(p[1][:2]) for p in x))}; same final state {a[sc]['state'] == b[sc]['state']}")
