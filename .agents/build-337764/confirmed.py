#!/usr/bin/env python3
"""The confirmed 337574 -> 337764 address set that retarget.py and pins.py share.

Agent material for the 2026-12-17 retarget. Not a repo tool, not in the build gate.
The tiers are .agents/build-337574/confirmed.py's: map_all.json IDENTICAL / RELOC-ONLY code and XREF-EXACT data,
XREF-BRACKET with 24 of 32 bytes equal, a resolver answer that sig_check.txt does not flag, then REDERIVED.

    python .agents/build-337764/confirmed.py     writes confirmed_map.json and prints the counts
"""
import json
import re
import struct
from pathlib import Path

HERE = Path(__file__).resolve().parent
A = Path('C:/Users/sean/projects/elite-analysis')

# Placed by hand: none so far (the one CHANGED address in src/, 0x1F761F0, appears only in a comment).
REDERIVED = {}

DENY_RANGES = []
DENY_SINGLE = set()


def denied(rva):
    return rva in DENY_SINGLE or any(lo <= rva <= hi for lo, hi in DENY_RANGES)


def _load(p):
    d = (A / p).read_bytes()
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    n = struct.unpack_from('<H', d, pe + 6)[0]
    o = pe + 24 + struct.unpack_from('<H', d, pe + 20)[0]
    secs = []
    for i in range(n):
        vs, va, rs, rp = struct.unpack_from('<IIII', d, o + 40 * i + 8)
        secs.append((va, vs, rp, rs))
    return d, secs


def _rd(x, rva, n):
    d, secs = x
    for va, vs, rp, rs in secs:
        if va <= rva < va + max(vs, rs):
            off = rva - va
            return b'\0' * n if off >= rs else d[rp + off:rp + off + n]
    return None


_EXE = {}


def _bracket_ok(old, new):
    if not _EXE:
        _EXE['o'] = _load('EliteDangerous64-337574.exe')
        _EXE['n'] = _load('EliteDangerous64-337764.exe')
    a, b = _rd(_EXE['o'], old, 32), _rd(_EXE['n'], new, 32)
    if a is None or b is None:
        return False
    return sum(1 for x, y in zip(a, b) if x == y) >= 24


def _resolver():
    ans = {}
    for ln in (HERE / 'sig_resolve.txt').read_text().splitlines():
        m = re.match(r'^0x([0-9A-F]+)\s+(?:code|data)\s+0x([0-9A-F]+)\s+\(', ln)
        if m:
            ans[int(m.group(1), 16)] = int(m.group(2), 16)
    return ans


def _flagged():
    bad = set()
    for ln in (HERE / 'sig_check.txt').read_text().splitlines():
        m = re.match(r'^(?:WRONG|UNRESOLVED) 0x([0-9A-F]+)', ln)
        if m:
            bad.add(int(m.group(1), 16))
    return bad


def build():
    """(confirmed old->new for old != new, every old key seen, why[old] source text, left[old] reason)."""
    conf, why, left, seen = {}, {}, {}, set()
    for e in json.loads((HERE / 'map_all.json').read_text()):
        old = int(e['rva'], 16)
        seen.add(old)
        new = int(e['new_rva'], 16) if e.get('new_rva') else None
        if new is None:
            left.setdefault(old, 'map %s' % e['status'])
        elif (e['kind'] == 'code' and e['status'] in ('IDENTICAL', 'RELOC-ONLY')) or \
                (e['kind'] == 'data' and e['status'] == 'XREF-EXACT'):
            conf.setdefault(old, new)
            why.setdefault(old, 'map %s' % e['status'])
        elif e['kind'] == 'data' and e['status'] == 'XREF-BRACKET' and _bracket_ok(old, new):
            conf.setdefault(old, new)
            why.setdefault(old, 'map XREF-BRACKET + content')
        else:
            left.setdefault(old, 'map %s' % e['status'])
    res, flagged = _resolver(), _flagged()
    for old, new in res.items():
        seen.add(old)
        if old not in conf and old not in flagged:
            conf[old] = new
            why[old] = 'resolver'
            left.pop(old, None)
    for old, new in REDERIVED.items():
        seen.add(old)
        conf[old] = new
        why[old] = 'rederived'
        left.pop(old, None)
    for old in list(conf):
        if denied(old):
            left[old] = 'deny list (map/resolver said 0x%X)' % conf.pop(old)
            why.pop(old, None)
    conf = {o: n for o, n in conf.items() if o != n}
    return conf, seen, why, left


if __name__ == '__main__':
    import collections
    conf, seen, why, left = build()
    out = [{'old': '0x%X' % o, 'new': '0x%X' % n, 'by': why[o]} for o, n in sorted(conf.items())]
    (HERE / 'confirmed_map.json').write_text(json.dumps(out, indent=1))
    print('confirmed (moved):', len(conf), ' left:', len(left), ' seen:', len(seen))
    print(collections.Counter(why.values()))
