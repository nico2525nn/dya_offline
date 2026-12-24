#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""readme_chart.py: draws the README's picture, readme_chart.png, from readme_chart.json. Needs Pillow and Noto Sans CJK JP."""
import json, os, subprocess
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__)); D = json.load(open(os.path.join(HERE, 'readme_chart.json')))
K = 2   # drawn at twice the size, then made smaller: smooth edges
SURFACE, INK, MUTED, GRID, OLD, NEW = '#ffffff', '#191919', '#666666', '#e6e6e6', '#f47230', '#257de0'
W, H, PAD, COL = 1600, 1290, 60, 700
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

text(PAD, 76, 'v1.1.0：カーソルの遅れは約 6〜8 分の 1、CPU も多くの場面で減少', 38, bold=True)
x = PAD
for name, c in (('指', INK), ('これまで', OLD), ('v1.1.0', NEW)):
    line([(x, 122), (x + 36, 122)], c, 6); x = text(x + 46, 130, name) + 36
for n, v in enumerate(D['devices']):
    x0 = PAD + n * (W - 2 * PAD - COL); x1 = x0 + COL
    text(x0, 200, v['name'], 30, bold=True)
    # the ways of the finger and of the cursor
    x = text(x0, 252, 'カーソルの遅れ', 26, bold=True); text(x + 20, 252, '平均 %.0f → %.0f ms' % tuple(v['delay']), 26)
    t, top, bottom = v['trace'], 276, 566
    a = [p[1] for s in t.values() for p in s]; lo, hi = min(a), max(a); t0, t1 = 150, 650
    X = lambda ms: x0 + (ms - t0) / (t1 - t0) * COL
    Y = lambda p: top + 14 + (hi - p) / (hi - lo) * (bottom - top - 28)
    for ms in range(t0, t1 + 1, 100):
        line([(X(ms), top), (X(ms), bottom)], GRID, 1)
        text(X(ms), bottom + 30, f'{(ms - t0) / 1000:.1f}' + (' 秒' if ms == t1 else ''), 22, MUTED, anchor='ls' if ms == t0 else 'rs' if ms == t1 else 'ms')
    for s, c, w in (('finger', INK, 3), ('old', OLD, 3), ('new', NEW, 3)): line([(X(m), Y(p)) for m, p in t[s] if t0 <= m <= t1], c, w)
    # CPU
    y = 672; x = text(x0, y, 'CPU', 26, bold=True); text(x + 20, y, '100 万サイクル／フレーム、短いほど軽い', 22, MUTED)
    left = x0 + 292; k = (COL - 292 - 60) / 10; y += 24
    for name, (old, new) in zip(D['scenes'], v['cpu']):
        text(x0, y + 32, name, 22)
        for i, (value, c) in enumerate(((old, OLD), (new, NEW))):
            bar(left, y + i * 22, value * k, 20, c); text(left + value * k + 10, y + i * 22 + 18, f'{int(value * 10 + .5 + 1e-6) / 10}', 22)
        y += 66
    line([(left, 690), (left, y - 14)], MUTED, 1)
    # start, memory
    y += 38
    for i, (name, value, unit) in enumerate((('起動（タイトルまで）', '%.2f → %.2f' % tuple(v['start']), '秒'), ('メモリ', ' → '.join(v['pss']), 'MB'))):
        x = x0 + i * 292; text(x, y, name, 22, MUTED); text(text(x, y + 46, value, 34, bold=True) + 8, y + 46, unit, 22)
line([(PAD, 1186), (W - PAD, 1186)], GRID, 1)
text(PAD, 1222, '軌跡：横は時間、縦は左右の位置。黒い線に近いほど遅れが小さい。「これまで」はカーソルを画面と一緒に描く方式で、表示時刻は計算値。', 21, MUTED)
text(PAD, 1256, 'CPU・起動・メモリ：「これまで」は v1.0.1。起動とメモリは、カーソルの方式を変える前の開発版の値。2026 年 12 月に実機で測定。', 21, MUTED)
im.resize((W, H), Image.LANCZOS).save(os.path.join(HERE, 'readme_chart.png'), optimize=True)
