"""Check every {"name", rva, len, {bytes}} pin entry in src/ against the 337574 exe (agent material, 2026-12-15).
Resolves rva given as a literal or as a constexpr name defined in the same file.  --fix rewrites the bytes of entries
whose only difference is bytes the exe holds differently (the caller reviews the report first)."""
import re, sys, glob, os
EXE = 'C:/Users/sean/projects/elite-analysis/EliteDangerous64-337574.exe'
data = open(EXE, 'rb').read()
import struct
pe = struct.unpack_from('<I', data, 0x3C)[0]
nsec = struct.unpack_from('<H', data, pe + 6)[0]
opt = struct.unpack_from('<H', data, pe + 20)[0]
secs = []
for i in range(nsec):
    o = pe + 24 + opt + 40 * i
    vs, va, rs, rp = struct.unpack_from('<IIII', data, o + 8)
    secs.append((va, vs, rp, rs))
def rd(rva, n):
    for va, vs, rp, rs in secs:
        if va <= rva < va + max(vs, rs):
            off = rp + rva - va
            return data[off:off + n]
    return None
ENT = re.compile(r'\{\s*"([^"]*)"\s*,\s*(0x[0-9A-Fa-f]+|\w+)\s*,\s*(\d+)\s*,\s*\{([^{}]*)\}\s*\}')
fix = '--fix' in sys.argv
tot = bad = 0
for p in sorted(glob.glob('src/**/*.h', recursive=True) + glob.glob('src/**/*.cpp', recursive=True)):
    s = open(p, encoding='utf-8', errors='replace', newline='').read()
    consts = {m.group(1): int(m.group(2), 16) for m in re.finditer(r'\b(k\w+)\s*=\s*(0x[0-9A-Fa-f]+)', s)}
    out = s
    for m in ENT.finditer(s):
        name, rv, n, body = m.groups()
        try:
            rva = int(rv, 16) if rv.startswith('0x') else consts[rv]
        except KeyError:
            continue
        try:
            old = bytes(int(x, 16) for x in re.findall(r'0x[0-9A-Fa-f]{1,2}', body))
        except ValueError:
            continue
        n = int(n)
        if len(old) != n:
            continue
        tot += 1
        new = rd(rva, n)
        if new != old:
            bad += 1
            line = s.count('\n', 0, m.start()) + 1
            print(f'{p}:{line} {name!r} rva {rva:#x} len {n}\n    pinned {old.hex()}\n    in exe {new.hex() if new else None}')
            if fix and new:
                nb = ', '.join(f'0x{b:02X}' for b in new)
                out = out.replace(m.group(0), m.group(0).replace(body, nb), 1)
    if fix and out != s:
        open(p, 'w', encoding='utf-8', newline='').write(out)
print(f'{tot} pin entries checked, {bad} differ')
