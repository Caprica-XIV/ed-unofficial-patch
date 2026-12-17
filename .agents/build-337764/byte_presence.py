"""Every byte array of 5+ bytes in src/ and tools/ that the old executable holds verbatim and the new one does not
(agent material, 2026-12-17).  Needs no address: it catches a pin whose rel32 or RIP displacement moved even when no
RVA is written near it.  Such a hit is a lead, not a verdict: read the array in context."""
import re, subprocess
A = 'C:/Users/sean/projects/elite-analysis/EliteDangerous64-%s.exe'
old = open(A % '337574', 'rb').read(); new = open(A % '337764', 'rb').read()
ARR = re.compile(r'\{\s*((?:0x[0-9A-Fa-f]{1,2}\s*,\s*){4,}0x[0-9A-Fa-f]{1,2})\s*,?\s*\}')
files = subprocess.run(['git', 'ls-files', 'src', 'tools'], capture_output=True, text=True).stdout.split()
seen = hit = 0
for p in files:
    if not p.endswith(('.h', '.cpp', '.inc', '.cs', '.py')):
        continue
    s = open(p, encoding='utf-8', errors='replace').read()
    for m in ARR.finditer(s):
        b = bytes(int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{1,2})', m.group(1)))
        seen += 1
        if len(b) >= 5 and old.find(b) >= 0 and new.find(b) < 0:
            hit += 1
            at = old.find(b)
            print('%s:%d len %d old@0x%X | %s' % (p, s.count('\n', 0, m.start()) + 1, len(b), at, b[:16].hex()))
print('%d arrays read, %d present in 337574 and absent from 337764' % (seen, hit))
