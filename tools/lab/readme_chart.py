#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""readme_chart.py: draws the README's picture, readme_chart.png, from readme_chart.json. Needs Pillow and Noto Sans CJK JP."""
import json, os, subprocess
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__)); D = json.load(open(os.path.join(HERE, 'readme_chart.json')))
K = 2   # drawn at twice the size, then made smaller: smooth edges
SURFACE, INK, MUTED, OLD, NEW = '#ffffff', '#191919', '#666666', '#f47230', '#257de0'
W, H, PAD, COL = 1600, 1060, 60, 680
def font(size, bold=False, cache={}):
    if (size, bold) not in cache:
        f, i = subprocess.run(['fc-match', '-f', '%{file}|%{index}', 'Noto Sans CJK JP' + (':bold' if bold else '')], capture_output=True, text=True).stdout.split('|')
        cache[size, bold] = ImageFont.truetype(f, size * K, index=int(i))
    return cache[size, bold]
im = Image.new('RGB', (W * K, H * K), SURFACE); d = ImageDraw.Draw(im)
def text(x, y, s, size=24, fill=INK, bold=False, anchor='ls'):
    d.text((x * K, y * K), s, fill=fill, font=font(size, bold), anchor=anchor); return x + d.textlength(s, font=font(size, bold)) / K
def line(points, fill, width): d.line([(x * K, y * K) for x, y in points], fill=fill, width=int(width * K), joint='curve')
def bar(x, y, w, h, fill): d.rounded_rectangle([x * K, y * K, (x + w) * K, (y + h) * K], 4 * K, fill=fill, corners=(False, True, True, False))

x = PAD
for name, c in (('指', INK), ('これまで', OLD), ('v1.1.6', NEW)):
    line([(x, 62), (x + 44, 62)], c, 8); x = text(x + 56, 73, name, 32) + 44
for n, v in enumerate(D['devices']):
    x0 = PAD + n * (W - 2 * PAD - COL); x1 = x0 + COL
    text(x0, 170, v['name'], 32, MUTED)
    text(x0, 236, 'カーソルの遅れ', 32, bold=True); text(x1, 236, '%.0f → %.0f ms' % tuple(v['delay']), 48, bold=True, anchor='rs')
    # the ways of the finger and of the cursor, half a second
    t, top, bottom, t0, t1 = v['trace'], 270, 540, 150, 650
    a = [p[1] for s in t.values() for p in s]; lo, hi = min(a), max(a)
    X = lambda ms: x0 + (ms - t0) / (t1 - t0) * COL
    Y = lambda p: top + (hi - p) / (hi - lo) * (bottom - top)
    for s, c in (('finger', INK), ('old', OLD), ('new', NEW)): line([(X(m), Y(p)) for m, p in t[s] if t0 <= m <= t1], c, 4)
    text(x0, 640, 'CPU', 32, bold=True)
    left = x0 + 190; k = (COL - 190 - 70) / 10.5; y = 672
    for name, (old, new) in zip(D['scenes'], v['cpu']):
        text(x0, y + 35, name, 28)
        for i, (value, c) in enumerate(((old, OLD), (new, NEW))):
            bar(left, y + i * 24, value * k, 22, c); text(left + value * k + 12, y + i * 24 + 20, f'{int(value * 10 + .5 + 1e-6) / 10}', 24)
        y += 72
im.resize((W, H), Image.LANCZOS).save(os.path.join(HERE, 'readme_chart.png'), optimize=True)
