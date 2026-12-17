"""Literals still spelling a 337574 address that confirmed.py moves, compared per file with HEAD (agent material).
A literal counts only if it was in the same file before the rewrite, so a new value that happens to equal an old one
is not reported when the file never held it.  Fixtures of older builds are skipped."""
import collections, re, subprocess, sys
sys.path.insert(0, '.agents/build-337764')
import confirmed
conf = confirmed.build()[0]
new_values = set(conf.values())
VA = 0x140000000
TOK = re.compile(r'(?<![0-9A-Za-z])(?:0[xX])?([0-9A-Fa-f]{6,9})(?![0-9A-Za-z])')
SKIP = re.compile(r'expect_|game_signatures\.inc|\.(dxbc|bin|dll|exe|png|jpg|zip|ico|cso|pyc)$|fixtures/', re.I)
files = subprocess.run(['git', 'ls-files', 'src', 'tools'], capture_output=True, text=True).stdout.split()
def values(t):
    c = collections.Counter()
    for m in TOK.finditer(t):
        tok = m.group(0)
        if not tok.lower().startswith('0x') and not any(ch in 'abcdefABCDEF' for ch in tok) and not tok.startswith('14'):
            continue
        v = int(m.group(1), 16); v = v - VA if v >= VA else v
        c[v] += 1
    return c
tot = 0
for f in files:
    if SKIP.search(f):
        continue
    text = open(f, encoding='utf-8', errors='replace').read()
    before = subprocess.run(['git', 'show', 'HEAD:' + f], capture_output=True).stdout.decode('utf-8', 'replace')
    a, b = values(before), values(text)
    for v, n in sorted(b.items()):
        if v in conf and v >= 0x100000 and a[v]:
            # a value that is also another address's new placement is expected to appear after the rewrite
            src_new = sum(a[o] for o, w in conf.items() if w == v) if v in new_values else 0
            stale = n - min(n, src_new)
            if stale:
                lines = [i + 1 for i, l in enumerate(text.split('\n')) if v in values(l)]
                print('%s 0x%X -> 0x%X x%d lines %s' % (f, v, conf[v], stale, lines[:6]))
                tot += stale
print('total', tot)
