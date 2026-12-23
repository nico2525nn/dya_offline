#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scenes.py LABEL [APK]: million CPU cycles per frame (60 a second assumed) of the whole app by scene: title, menu, at
bat, at bat with a finger moving on a virtual panel (250 reports a second, like a real one), and played with swipes.
D, PORT, LAB_TAPS as for latency.py; a picture of each scene goes to $LAB_OUT, to see that it was the right one.
Any build the shell may profile: a debuggable one, or a release with <profileable android:shell="true"/> added.
Compare builds in turns (A B B A). The clock rises with the finger down, and waits for memory then take more cycles."""
import os, random, re, subprocess, sys, time
label, apk = sys.argv[1], (sys.argv[2:] + [''])[0]; sys.argv = sys.argv[:1]
from bench import adb, launch_blind, only_the_game, sh, D, OUT, P
from latency import Panel
NDK = os.path.expanduser('~/Android/Sdk/ndk/30.0.16248370')
W, H = [int(x) for x in re.findall(r'(\d+)x(\d+)', sh('wm size'))[-1]]
def stat(name, sec, during=None):
    p = subprocess.Popen(['adb', '-s', D, 'shell', f'cd /data/local/tmp; ./simpleperf stat --app {P} -p {pid} --per-thread -e cpu-cycles --duration {sec} > s.txt 2>&1; sleep .5; cat s.txt'], stdout=subprocess.PIPE, text=True)
    if during: during(sec)
    d = {}
    for l in p.communicate()[0].splitlines():
        m = re.match(r'\s*(.+?)\s+(\d+)\s+(\d+)\s+([\d,.]+)\s+cpu-cycles', l)
        if not m: continue
        k = 'V8 worker' if m[1].startswith('V8') else 'binder' if m[1].startswith('binder') else m[1]
        d[k] = d.get(k, 0) + float(m[4].replace(',', '')) / sec / 60e6
    with open(f'{OUT}/scene_{D[:4]}_{label}_{name}.png', 'wb') as f: subprocess.run(['adb', '-s', D, 'exec-out', 'screencap', '-p'], stdout=f)
    print(D[:4], label, name, f'{sum(d.values()):.2f}', ' '.join(f'{k}:{v:.2f}' for k, v in sorted(d.items(), key=lambda x: -x[1])[:5]), flush=True)
def play(sec):
    r = random.Random(3); end = time.time() + sec
    while time.time() < end:
        x, y = r.randint(W * 3 // 10, W * 7 // 10), r.randint(H * 55 // 100, H * 8 // 10)
        sh(f'input swipe {x} {y} {x + r.randint(-W // 6, W // 6)} {y - r.randint(0, H // 6)} 90; sleep .3; input tap {W // 2} {H * 6 // 10}'); time.sleep(r.random() * .8)
if apk and 'Success' not in adb('install', '-r', '-d', apk): sys.exit('install failed')
os.makedirs(OUT, exist_ok=True); adb('push', NDK + '/simpleperf/bin/android/arm64/simpleperf', '/data/local/tmp/simpleperf')
launch_blind(); time.sleep(4); only_the_game(); pid = sh('pidof ' + P).split()[0]
stat('title', 6)
taps = os.environ.get('LAB_TAPS', '540,1479;921,2415;921,2415').split(';')
adb('shell', 'input', 'tap', *taps[0].split(',')); time.sleep(3); stat('menu', 5)
for t in taps[1:]: adb('shell', 'input', 'tap', *t.split(',')); time.sleep(3)
time.sleep(9); stat('bat', 8)
panel = Panel(); panel.swing(11); time.sleep(1.5); stat('finger', 8); time.sleep(2); panel.close()
only_the_game(); stat('play', 25, play)
