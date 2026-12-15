"""Every `{0x.., 0x.., ...}` byte array of 5+ bytes in src/ against the 337574 exe at the RVAs written within 10 lines
(agent material, 2026-12-15).  Classes: OK (exact), STALE (same bytes but a 4-byte window), UNKNOWN (no RVA matches)."""
import re, glob, sys
exec(open('.agents/build-337574/pin_tables.py').read().split("ENT = ")[0])
ARR = re.compile(r'\{\s*((?:0x[0-9A-Fa-f]{2}\s*,\s*){4,}0x[0-9A-Fa-f]{2})\s*\}')
RV = re.compile(r'\b0x([0-9A-Fa-f]{5,7})\b')
res = {'OK': 0, 'STALE': [], 'UNKNOWN': []}
for p in sorted(glob.glob('src/**/*.h', recursive=True) + glob.glob('src/**/*.cpp', recursive=True)):
    s = open(p, encoding='utf-8', errors='replace', newline='').read()
    ls = s.split('\n')
    consts = {m.group(1): int(m.group(2), 16) for m in re.finditer(r'\b(k\w+)\s*=\s*(0x[0-9A-Fa-f]+)', s)}
    for m in ARR.finditer(s):
        old = bytes(int(x, 16) for x in re.findall(r'0x[0-9A-Fa-f]{2}', m.group(1)))
        ln = s.count('\n', 0, m.start())
        ctx = '\n'.join(ls[max(0, ln - 10):ln + 3])
        cands = {int(x, 16) for x in RV.findall(ctx)}
        for nm in re.findall(r'\bk\w+', ctx):
            if nm in consts: cands.add(consts[nm])
        cands = {c for c in cands if 0x1000 <= c < 0x6400000}
        pre = re.search(r'(0x[0-9A-Fa-f]{5,7})u?\s*,\s*\{\s*$', s[max(0, m.start() - 40):m.start() + 1])
        if pre: cands = {int(pre.group(1), 16)}
        best = None
        for c in sorted(cands):
            for d in range(0, 1):
                new = rd(c + d, len(old))
                if new is None: continue
                diff = [i for i in range(len(old)) if old[i] != new[i]]
                if not diff:
                    best = ('OK', c, new, diff); break
                if len(diff) <= 4 and diff[-1] - diff[0] < 4 or (len(diff) <= 8 and diff[-1] - diff[0] < 8):
                    if best is None or best[0] != 'OK': best = ('STALE', c, new, diff)
            if best and best[0] == 'OK': break
        if best is None:
            res['UNKNOWN'].append((p, ln + 1, len(old))); continue
        if best[0] == 'OK': res['OK'] += 1
        else: res['STALE'].append((p, ln + 1, best[1], old, best[2], best[3]))
print('OK', res['OK'], 'STALE', len(res['STALE']), 'UNKNOWN', len(res['UNKNOWN']))
for p, ln, rva, old, new, diff in res['STALE']:
    print(f'STALE {p}:{ln} rva {rva:#x} diff at {diff}\n   old {old.hex()}\n   new {new.hex()}')
if '-v' in sys.argv:
    for u in res['UNKNOWN']: print('UNKNOWN', *u)
