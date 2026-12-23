#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""cpuprof.py rec LABEL [SECONDS]: samples the JS thread at bat (simpleperf, V8 told to write its code map) on a
debuggable build ($D, $PORT, $LAB_TAPS as for latency.py) into $LAB_OUT; NOGO=1 profiles what is on now without a start.
cpuprof.py rep LABEL [SO]: where the user-mode time went in ms per drawn frame: by library, by our innermost
function, leaf functions, inclusive. SO: the unstripped libdyart.so of the installed build
(default build/native/source/arm64-v8a/libdyart.so). Kernel time is not in it."""
import bisect, collections, json, os, re, subprocess, sys, time
NDK = os.path.expanduser('~/Android/Sdk/ndk/30.0.16248370'); HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.environ.get('LAB_OUT') or os.path.join(HERE, '..', '..', 'build', 'lab')
def rec(label, sec):
    sys.argv = sys.argv[:1]
    import bench; from bench import adb, js, sh, D, P
    sh('setprop debug.dyart.v8flags "--perf-basic-prof --perf-basic-prof-path=/data/data/%s/cache"' % P)
    if not os.environ.get('NOGO'):
        sh('run-as %s sh -c "rm -f cache/perf-*.map"' % P); bench.launch(); bench.to_bat(); time.sleep(4)
    adb('push', NDK + '/simpleperf/bin/android/arm64/simpleperf', '/data/local/tmp/simpleperf')
    pid = sh('pidof ' + P).split()[0]
    tid = [l.split()[0] for l in sh('for t in /proc/%s/task/*; do echo "$(basename $t) $(cat $t/comm)"; done' % pid).splitlines() if 'dya-js' in l][0]
    js('__host.stats(true); "ok"')
    sh(f'cd /data/local/tmp; ./simpleperf record --app {P} -t {tid} -e {os.environ.get('EV', 'cpu-clock:u')} -f 3000 --call-graph fp --duration {sec} -o p.data')
    n = json.loads(js('JSON.stringify(__host.stats(true))'))['renderFrames']
    os.makedirs(OUT, exist_ok=True); subprocess.run(['adb', '-s', D, 'pull', '/data/local/tmp/p.data', f'{OUT}/{label}.data'], capture_output=True)
    open(f'{OUT}/{label}.map', 'w').write(sh(f'run-as {P} cat cache/perf-{pid}.map')); json.dump({'frames': n, 'sec': sec}, open(f'{OUT}/{label}.json', 'w'))
    sh("setprop debug.dyart.v8flags ''")
def rep(label, so):
    m = []
    for l in open(f'{OUT}/{label}.map', errors='replace'):
        p = l.rstrip('\n').split(' ', 2)
        if len(p) == 3: m.append((int(p[0], 16), int(p[1], 16), p[2]))
    idx = {}  # later entries win
    starts = sorted((a, i) for i, (a, n, s) in enumerate(m)); ks = [a for a, i in starts]
    def jit(ip):
        k = bisect.bisect_right(ks, ip) - 1; best = None
        for j in range(k, max(-1, k - 40), -1):
            a, i = starts[j]
            if a <= ip < a + m[i][1] and (best is None or i > best): best = i
        return m[best][2] if best is not None else None
    sys.path.insert(0, NDK + '/simpleperf')
    from simpleperf_report_lib import ReportLib
    lib = ReportLib(); lib.SetRecordFile(f'{OUT}/{label}.data')
    samples = []; need = set()
    while True:
        s = lib.GetNextSample()
        if s is None: break
        y = lib.GetSymbolOfCurrentSample(); c = lib.GetCallChainOfCurrentSample()
        ch = [(s.ip, y.dso_name, y.vaddr_in_file, y.symbol_name)] + [(c.entries[i].ip, c.entries[i].symbol.dso_name, c.entries[i].symbol.vaddr_in_file, c.entries[i].symbol.symbol_name) for i in range(c.nr)]
        samples.append((s.period, ch))
        for ip, d, v, n in ch:
            if d.endswith('libdyart.so'): need.add(v)
    need = sorted(need)
    out = subprocess.run([NDK + '/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-symbolizer', '-e', so, '--functions=linkage', '--no-inlines', '--demangle', '--output-style=GNU'], input='\n'.join(hex(v) for v in need), capture_output=True, text=True).stdout.splitlines()
    nm = dict(zip(need, out[0::2]))
    def name(f):
        ip, d, v, n = f
        if d.endswith('libdyart.so'): return 'dy', re.sub(r'\(.*', '', nm.get(v, '?'))
        j = jit(ip) if d in ('unknown', '//anon', '') or 'anon' in d else None
        if j: return 'js', j
        return os.path.basename(d), n
    tot = sum(p for p, _ in samples)
    meta = json.load(open(f'{OUT}/{label}.json')); NF, T, dur = meta['frames'], meta['sec'], tot / 1e9
    ms = lambda p: p / 1e6 / NF
    cat = collections.Counter(); leaf = collections.Counter(); incl = collections.Counter(); bind = collections.Counter(); own = collections.Counter(); vb = collections.Counter()
    for p, ch in samples:
        ns = [name(f) for f in ch]
        k, n = ns[0]
        isv8 = lambda q: q[0] == 'dy' and (q[1].startswith('v8::') or 'Builtin' in q[1] or q[1].startswith('_Z') )
        cat[('v8' if isv8((k, n)) else 'builtin' if k == 'dy' and not n.startswith('rt::') else 'rt' if k == 'dy' else k)] += p
        leaf[(k, n)] += p
        for q in set(ns): incl[q] += p
        f = next((q for q in ns if q[0] == 'js' or q[0] == 'dy' and q[1].startswith('rt::')), None)   # who asked for it
        if f and f[0] == 'js':
            own[re.sub(r'^JS:.', '', f[1])] += p
            if ns[0] != f: vb[(re.sub(r'^JS:.', '', f[1])[:60], ns[0][1][:70])] += p
        for q in ns:
            if q[0] == 'dy' and q[1].startswith('rt::'): bind[q[1]] += p; break
            if q[0] == 'js': bind['JS'] += p; break
        else: bind['(none: ' + ns[0][0] + ')'] += p   # a library's frames without frame pointers end the chain
    print(f'total {ms(tot):.3f} ms/frame, {dur / T * 1000:.0f} ms/s, {len(samples)} samples')
    P = lambda t, c, n: print('\n== ' + t + '\n' + '\n'.join(f'{ms(v):7.3f}  {k if isinstance(k, str) else k[0] + "  " + k[1][:150]}' for k, v in c.most_common(n)))
    P('category of the leaf', cat, 20); P('innermost own function (with what it calls)', bind, 45); P('JS functions with the V8 builtins and driver code they call directly', own, 45); P('of it: what they call', vb, 45); P('leaf', leaf, 60); P('inclusive', incl, 130)
if __name__ == '__main__':
    if sys.argv[1] == 'rec': rec(sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 12)
    else: rep(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else os.path.join(HERE, '..', '..', 'build/native/source/arm64-v8a/libdyart.so'))
