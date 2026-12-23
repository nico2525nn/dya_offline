#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""order.py SO DATA... > android/app/src/main/cpp/hot.order: the functions of libdyart that samples of cpuprof.py
(their .data files, all of the build whose unstripped library is SO) ran in, the most frequent first. The linker
puts them next to each other: a frame then runs in some 80 pages of code instead of 370. Names it does not know
any more do no harm; make the list again after V8 or much of the runtime changed."""
import bisect, collections, os, subprocess, sys
NDK = os.path.expanduser('~/Android/Sdk/ndk/30.0.16248370'); sys.path.insert(0, NDK + '/simpleperf')
from simpleperf_report_lib import ReportLib
so = sys.argv[1]; at = collections.Counter()
for f in sys.argv[2:]:
    lib = ReportLib(); lib.SetRecordFile(f)
    while lib.GetNextSample() is not None:
        y, c = lib.GetSymbolOfCurrentSample(), lib.GetCallChainOfCurrentSample()
        for s, weight in [(y, 1)] + [(c.entries[i].symbol, 0.2) for i in range(c.nr)]:
            if s.dso_name.endswith('libdyart.so'): at[s.vaddr_in_file] += weight
syms = []
for l in subprocess.run([NDK + '/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-nm', '-S', '--defined-only', so], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 4 and p[2] in 'tTwW': syms.append((int(p[0], 16), int(p[1], 16), p[3]))
syms.sort(); starts = [a for a, _, _ in syms]; hot = collections.Counter(); size = {}
for v, w in at.items():
    i = bisect.bisect_right(starts, v) - 1
    if i < 0 or v >= syms[i][0] + max(syms[i][1], 4): continue
    a, n, name = syms[i]
    if name.startswith('Builtins_'): continue   # V8's builtins are one piece
    while i >= 0 and syms[i][0] == a: hot[syms[i][2]] += w; i -= 1   # all names of a function folded into another
    size[a] = n
print(f'{len(size)} functions, {sum(size.values()) // 1024} KB, now in {len({p for a, n in size.items() for p in range(a >> 12, (a + n >> 12) + 1)})} pages', file=sys.stderr)
print('\n'.join(n for n, _ in hot.most_common()))
