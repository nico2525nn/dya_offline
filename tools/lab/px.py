# SPDX-License-Identifier: GPL-3.0-or-later
"""px.py APK LABEL [bat defend]: every 20 steps from the title through the menus into play, hashes of the WebGL
canvas, the 2D canvas and every matrix of the scene (bits) -> px_LABEL.json; compare two runs with pxcmp.py"""
import sys; from lab import *
apk, label = sys.argv[1], sys.argv[2]; scenes = sys.argv[3:] or ['bat', 'defend']
N = int(os.environ.get('N', '2400')); out = {}
for sc in scenes:
    start(apk if sc == scenes[0] else '-', tuple(os.environ.get('EXTRA', '').split()))
    js('__lab.hashAt=20; "ok"')
    to_batting(sc == 'defend'); shot(f'{OUT}/px_{label}_{sc}_a.png')
    for k in range(N // 80):
        if sc == 'bat': js(f'__lab.drag(__lab.n+5,500,{Y(1500)},{500 + (k*37)%160 - 80},{Y(1500 + (k*53)%200 - 100)},8); __lab.tap(__lab.n+40,540,{Y(1100)}); "ok"')
        else: js(f'__lab.drag(__lab.n+5,540,{Y(1500)},{540 + (k*37)%200 - 100},{Y(1500 + (k*53)%200 - 100)},10); __lab.tap(__lab.n+50,540,{Y(1300)}); "ok"')
        run(80)
    shot(f'{OUT}/px_{label}_{sc}_b.png')
    out[sc] = {'hashes': json.loads(js('JSON.stringify(__lab.hashes)')), 'state': state(), 'errors': js('JSON.stringify(__rt.errors)')}
    print(sc, len(out[sc]['hashes']), out[sc]['state'], out[sc]['errors'], flush=True)
json.dump(out, open(f'{OUT}/px_{label}.json', 'w'))
