"""Slot-by-slot check of every pointer table among the confirmed data addresses (337337 -> 337574).

For each data address of confirmed.py that starts with a code pointer, read qwords while they stay code pointers; each old
slot, carried through the unit map (allfn.csv from `build_diff.py map --all-functions`), must equal the slot at the new
address.  IDENTICAL / RELOC-ONLY units carry an offset-for-offset placement; any other unit makes the slot UNPLACED.

usage: python verify_vtables.py <allfn.csv>
"""
import bisect, csv, struct, sys, os
sys.path.insert(0, os.path.dirname(__file__))
import confirmed
A = 'C:/Users/sean/projects/elite-analysis/'
def load(p):
    d = open(p, 'rb').read(); pe = struct.unpack_from('<I', d, 0x3c)[0]; n = struct.unpack_from('<H', d, pe + 6)[0]
    o = pe + 24 + struct.unpack_from('<H', d, pe + 20)[0]; s = []
    for i in range(n):
        vs, va, rs, rp = struct.unpack_from('<IIII', d, o + 40 * i + 8); s.append((va, vs, rp, rs))
    return d, s
def rd(x, rva, n):
    d, s = x
    for va, vs, rp, rs in s:
        if va <= rva < va + rs: return d[rp + rva - va: rp + rva - va + n]
    return None
O = load(A + 'EliteDangerous64-337337.exe'); N = load(A + 'EliteDangerous64-337574.exe')
VA = 0x140000000
rows = [r for r in csv.DictReader(open(sys.argv[1])) if r['old_start'] and r['new_start']]
rows.sort(key=lambda r: int(r['old_start'], 16)); starts = [int(r['old_start'], 16) for r in rows]
def place(rva):
    i = bisect.bisect_right(starts, rva) - 1
    if i < 0: return None
    r = rows[i]; o = int(r['old_start'], 16)
    if rva >= o + int(r['old_len']): return None
    if r['status'] in ('IDENTICAL', 'RELOC-ONLY'): return int(r['new_start'], 16) + (rva - o)
    if rva == o: return int(r['new_start'], 16) if r['status'] == 'CHANGED' else None   # an entry maps to the entry
    return None
conf, _, why, _ = confirmed.build()
text_hi = 0x4E63B5E
tables = ok = bad = unplaced = 0; bads = []
cands = sorted({o for o in conf if 0x4E64000 <= o < 0x5F2B000} | {o for o in confirmed.build()[1] if 0x4E64000 <= o < 0x5F2B000})
for old in cands:
    new = conf.get(old, old)
    a = rd(O, old, 8)
    if a is None or len(a) < 8: continue
    v = struct.unpack('<Q', a)[0] - VA
    if not (0x1000 <= v < text_hi): continue
    tables += 1; k = 0; mism = []
    while k < 64:
        ob = rd(O, old + 8 * k, 8); nb = rd(N, new + 8 * k, 8)
        if not ob or not nb: break
        ov = struct.unpack('<Q', ob)[0] - VA; nv = struct.unpack('<Q', nb)[0] - VA
        if not (0x1000 <= ov < text_hi): break
        p = place(ov)
        if p is None: unplaced += 1; mism.append((k, 'unplaced', hex(ov), hex(nv)))
        elif p != nv: bad += 1; mism.append((k, 'MISMATCH', hex(ov), hex(p), hex(nv)))
        else: ok += 1
        k += 1
    if mism: bads.append((hex(old), hex(new), k, mism))
print('pointer tables', tables, 'slots ok', ok, 'mismatch', bad, 'unplaced', unplaced)
for b in bads: print(b[0], '->', b[1], 'slots', b[2], b[3][:4])
