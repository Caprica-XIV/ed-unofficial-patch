"""Lockstep disassembly of every same-length CHANGED unit (337337 -> 337574); tabulate instruction pairs that differ other
than in a rel32 / RIP-relative displacement.  A struct shift shows as the same (mnemonic, old disp -> new disp) many times.

usage: python changed_scan.py <allfn.csv> -> prints the top patterns and writes changed_scan.txt (every pair)
"""
import csv, collections, struct, sys, os
import capstone
from capstone import x86
A = 'C:/Users/sean/projects/elite-analysis/'
VA = 0x140000000
def load(p):
    d = open(p, 'rb').read(); pe = struct.unpack_from('<I', d, 0x3c)[0]; n = struct.unpack_from('<H', d, pe + 6)[0]
    o = pe + 24 + struct.unpack_from('<H', d, pe + 20)[0]
    s = []
    for i in range(n):
        vs, va, rs, rp = struct.unpack_from('<IIII', d, o + 40 * i + 8); s.append((va, vs, rp, rs))
    return d, s
def rd(x, rva, n):
    d, s = x
    for va, vs, rp, rs in s:
        if va <= rva < va + rs: return d[rp + rva - va: rp + rva - va + n]
O = load(A + 'EliteDangerous64-337337.exe'); N = load(A + 'EliteDangerous64-337574.exe')
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64); md.detail = True
def key(i):
    b = bytearray(i.bytes)
    if i.mnemonic in ('call', 'jmp') or i.mnemonic.startswith('j'):
        if i.imm_size in (1, 4):
            for k in range(i.imm_offset, i.imm_offset + i.imm_size): b[k] = 0
    for op in i.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base == x86.X86_REG_RIP:
            for k in range(i.disp_offset, i.disp_offset + 4): b[k] = 0
    return bytes(b)
def disp(i):
    for op in i.operands:
        if op.type == x86.X86_OP_MEM and op.mem.base != x86.X86_REG_RIP: return op.mem.disp
    return None
rows = [r for r in csv.DictReader(open(sys.argv[1])) if r['status'] == 'CHANGED' and r['old_len'] == r['new_len']]
pat = collections.Counter(); ex = {}; per = collections.Counter(); out = open(os.path.join(os.path.dirname(__file__), 'changed_scan.txt'), 'w')
for r in rows:
    o, n, l = int(r['old_start'], 16), int(r['new_start'], 16), int(r['old_len'])
    a = list(md.disasm(rd(O, o, l), VA + o)); b = list(md.disasm(rd(N, n, l), VA + n))
    if len(a) != len(b): per['len-differs'] += 1; continue
    for x, y in zip(a, b):
        if key(x) != key(y):
            da, db = disp(x), disp(y)
            k = (x.mnemonic, y.mnemonic, da, db) if da is not None and db is not None and x.mnemonic == y.mnemonic else ('other', x.mnemonic, y.mnemonic)
            pat[k] += 1; ex.setdefault(k, (hex(o), x.address - VA - o, x.mnemonic + ' ' + x.op_str, y.mnemonic + ' ' + y.op_str))
            per[hex(o)] += 1
            out.write('0x%X+0x%X %s | %s\n' % (o, x.address - VA - o, x.mnemonic + ' ' + x.op_str, y.mnemonic + ' ' + y.op_str))
print('units', len(rows), 'with a non-displacement difference', sum(1 for k in per if k.startswith('0x')))
for k, c in pat.most_common(25): print(c, k, ex[k])
