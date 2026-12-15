"""Scan src/ and tools/ for every hex literal in the 337337 image range (build-bound candidates).

usage: python scan_all.py <repo>  -> .agents/build-337574/scan_all_rvas.txt (one RVA per line) + per-file counts
Agent material for the 337337 -> 337574 retarget; not a repo tool, not in the build gate.
"""
import collections, os, re, subprocess, sys
repo = sys.argv[1]
VA = 0x140000000
HI = 0x64DC000
HEX = re.compile(r'(?<![0-9A-Za-z_])0[xX]([0-9A-Fa-f]{5,9})[uUlL]*(?![0-9A-Za-z_])')
IDENT = re.compile(r'(?<=_)(14[0-9A-Fa-f]{7})(?![0-9A-Za-z])')
files = subprocess.run(['git', 'ls-files', 'src', 'tools'], cwd=repo, capture_output=True, text=True).stdout.split()
hits = collections.defaultdict(set)
for f in files:
    if f == 'src/common/game_signatures.inc' or re.search(r'\.(dxbc|bin|dll|exe|png|jpg|zip|ico|cso|pyc)$', f, re.I):
        continue
    try:
        text = open(os.path.join(repo, f), 'rb').read().decode('utf-8', 'replace')
    except Exception:
        continue
    for line in text.split('\n'):
        for m in HEX.finditer(line):
            v = int(m.group(1), 16)
            if v >= VA:
                v -= VA
            if 0x1000 <= v < HI:
                hits[v].add(f)
        for m in IDENT.finditer(line):
            v = int(m.group(1), 16) - VA
            if 0x1000 <= v < HI:
                hits[v].add(f)
with open(os.path.join(repo, '.agents', 'build-337574', 'scan_all_rvas.txt'), 'w') as fh:
    fh.write('# every hex literal in the 337337 image range found in src/ and tools/\n')
    for v in sorted(hits):
        fh.write('0x%X\n' % v)
print('distinct literals:', len(hits))
bf = collections.Counter(f for s in hits.values() for f in s)
for f, n in bf.most_common(15): print('%5d %s' % (n, f))
