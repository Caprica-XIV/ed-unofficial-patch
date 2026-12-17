"""The edits after retarget.py --apply and pins.py --apply-new that no map can make (agent material, 2026-12-17):
the 11 Python Oculus fingerprints, byte pins that hold a rel32 or RIP displacement (their bytes are read from the
337764 executable at the retargeted RVA), rig values derived from moved addresses, build_diff.py's seed list, the
heap manager's object address, and build labels on lines with no moved address.
Each edit asserts it applies.  Run from the repository root."""
import glob
import json
import re
import struct
import subprocess
import sys
import time

sys.path.insert(0, '.agents/build-337764')
import confirmed

EXE = 'C:/Users/sean/projects/elite-analysis/EliteDangerous64-337764.exe'
DATA = open(EXE, 'rb').read()
_pe = struct.unpack_from('<I', DATA, 0x3C)[0]
_o = _pe + 24 + struct.unpack_from('<H', DATA, _pe + 20)[0]
_SECS = [struct.unpack_from('<IIII', DATA, _o + 40 * i + 8) for i in range(struct.unpack_from('<H', DATA, _pe + 6)[0])]


def exe(rva, n):
    for vs, va, rs, rp in _SECS:
        if va <= rva < va + rs:
            return DATA[rp + rva - va: rp + rva - va + n]
    raise SystemExit('not in the file: 0x%X' % rva)


def edit(path, fn):
    with open(path, encoding='utf-8', newline='') as fh:
        old = fh.read()
    s = fn(old)
    if s != old:
        for attempt in range(20):   # Windows now and then refuses an open for write while a scanner holds the file
            try:
                with open(path, 'w', encoding='utf-8', newline='') as fh:
                    fh.write(s)
                break
            except OSError:
                if attempt == 19:
                    raise
                time.sleep(0.5)


def sub(path, pairs):
    def fn(s):
        for a, b, n in pairs:
            if s.count(a) == 0 and s.count(b) >= 1:
                continue
            assert s.count(a) == n, (path, a, s.count(a))
            s = s.replace(a, b)
        return s
    edit(path, fn)


HEXBYTE = re.compile(r'0x[0-9A-Fa-f]{2}')


def repin(path, name, rva, keep=()):
    """Give the byte array `name` the executable's bytes at `rva`, keeping its layout.  `keep`: offsets whose value
    in the source is deliberate (a patched byte)."""
    def fn(s):
        m = re.search(r'\b%s\b[^={;]*=?\s*\{' % re.escape(name), s)
        assert m, (path, name)
        end = s.index('}', m.end())
        toks = list(HEXBYTE.finditer(s, m.end(), end))
        new = exe(rva, len(toks))
        out, last = [], 0
        for i, t in enumerate(toks):
            out.append(s[last:t.start()])
            out.append(t.group(0) if i in keep else '0x%02X' % new[i])
            last = t.end()
        out.append(s[last:])
        return ''.join(out)
    edit(path, fn)


# tools/hook_signatures.py: its self-test fixtures are synthetic addresses, not the game's.  Put the file back and change
# only the usage example's executable name.
subprocess.run(['git', 'checkout', 'HEAD', '--', 'tools/hook_signatures.py'], check=True)
sub('tools/hook_signatures.py', [('analysis/EliteDangerous64-337574.exe ^', 'analysis/EliteDangerous64-337764.exe ^', 1)])

# The 11 whole-body fingerprints of tools/elite_oculus.py (pins.py prints each with the old exe reproducing the old value).
sub('tools/elite_oculus.py', [('0x' + o, '0x' + n, 1) for o, n in (l.split() for l in """\
04B53B02306A8E0C 8962E9501AC96FEF
4A644ECA6A9C2ED1 70EC6AA1B1D576D7
7E6536E7A157DCBC 9B1799AE547D6308
A0AC49075CF3E4AD DF50F8181A6795D0
8432540FDA3F5208 5268A938688D54C7
DE0FF1AAF04ABA08 EA110C91208D8C7E
3DCD1D2762343D11 A68925E44C478A5C
CED68ED3231AEDFF 17A8AB6E2BC559DC
567092CE78E77768 E83D0EB5CC1C4ECC
9CA580FE8F0A0DB5 BE03F3663D82F108
9642FE95D4137725 C48662E5F7BEF465""".split('\n'))])

# ---- byte pins that hold a displacement (byte_presence.py lists them) ----------------------------------------------
CD = 'src/d3d11/carrier_door_occlusion_core.h'
repin(CD, 'kEvalTestSphereCall', 0x439D04C)
repin(CD, 'kEvalTestBoxCall', 0x439D13D)
repin(CD, 'kBucketTestSphereCall', 0x4342413)
NOF = 'src/d3d11/native_on_foot.cpp'
repin(NOF, 'kReticleExpect', 0x1A547A0)
sub(NOF, [('original rel32 (0x02988777 on 337764)', 'original rel32 (0x%08X on 337764)' % struct.unpack('<I', exe(0x1A547A5, 4))[0], 1)])
CORE = 'src/d3d11/native_on_foot_core.h'
repin(CORE, 'kWeaponUiBranchBefore', 0x1AF0B60)
repin(CORE, 'kWeaponUiBranchAfter', 0x1AF0B60, keep=(9,))
repin(CORE, 'kHrcSubmitPrologue', 0x1A53AD0)
repin(CORE, 'kHumanoidArRenderPrologue', 0x1A53480)
sub('src/d3d11/native_on_foot_f87.h', [('{0x8B, 0x15, 0x36, 0xFB, 0x66, 0x04}',
                                       '{%s}' % ', '.join('0x%02X' % b for b in exe(0x195BB90, 6)), 1)])
OCC = 'src/d3d11/vr_occlusion_eye_core.h'
repin(OCC, 'kSite1Head', 0x36424D0)
repin(OCC, 'kSite1Call', 0x364251A)
repin(OCC, 'kSite2Call', 0x3649D30)

# ---- rig values derived from moved addresses ----------------------------------------------------------------------
# The carrier door rig: kTestBoxRva is 0x28D2F30; TestSphere's synthetic call lands at kTestSphereRva + 27 - 811.
RIG = 'tools/carrier_door_occlusion_test/carrier_door_occlusion_test.cpp'
sub(RIG, [('"0x28D2BB0"', '"0x28D2F30"', 1),
          ('Synthetic TestBox (0x28D2BB0)', 'Synthetic TestBox (0x28D2F30)', 1),
          ('calls (0x28D3610 + 27 + (-811)) = 0x28D3300!', 'calls (0x28D3990 + 27 + (-811)) = 0x28D3680!', 1),
          ('And at 0x28D3300 (synthetic', 'And at 0x28D3680 (synthetic', 1),
          ('synthetic TestAABB at 0x28D3300', 'synthetic TestAABB at 0x28D3680', 1),
          ('call 0x28D3300', 'call 0x28D3680', 1),
          ('base + 0x28D3300u', 'base + 0x28D3680u', 1)])
# The UI panel's init site: the next instruction is site + 17, and the site is kUiPanelSiteRva[0] = 0x460127A.
sub('tools/ui_quality_test/ui_quality_test.cpp', [('uiPanelDisp(0x144600ECBull, 0x144E8FB68ull', 'uiPanelDisp(0x14460128Bull, 0x144E8FB68ull', 1)])

# ---- build_diff.py's seed list and history ----------------------------------------------------------------------
conf, _, _, _ = confirmed.build()


def build_diff(s):
    if 'to build 337764' in s:
        return s
    for rva in (0x439CB00, 0x43BEF20, 0x43AF480, 0x43ADE80, 0x4341F00, 0x43A8B20, 0x439FB40, 0x3712F90, 0x43DBD6E,
                0x43DBDEF, 0x4D2F330, 0x4D33B70, 0x43DB2F0, 0x4343170, 0x4E46B0, 0x4E4490):
        a, b = '"rva": 0x%X,' % rva, '"rva": 0x%X,' % conf.get(rva, rva)
        if s.count(a) == 1:
            s = s.replace(a, b)
        else:
            assert s.count(b) == 1, a
    for a, b in (("334473 to 334925, 334925 to 337337 and 337337 to 337574 steps ran the same way with --rvas-file\nand --seed (.agents/build-334925/, .agents/build-337337/, .agents/build-337574/):",
                  "334473 to 334925, 334925 to 337337, 337337 to 337574 and 337574 to 337764 steps ran the same way\nwith --rvas-file and --seed (.agents/build-<new>/):"),
                 ("build 337574), so --old must be that build;", "build 337764), so --old must be that build;"),
                 ("2026-12-15 (.agents/build-337574/; every target maps RELOC-ONLY or IDENTICAL, unit lengths unchanged).",
                  "2026-12-15 (.agents/build-337574/; every target maps RELOC-ONLY or IDENTICAL, unit lengths unchanged), and\n"
                  "# to build 337764 on 2026-12-17 (.agents/build-337764/; the same).")):
        nl = '\r\n' if '\r\n' in s else '\n'
        a, b = a.replace('\n', nl), b.replace('\n', nl)
        assert s.count(a) == 1 or b in s, a
        s = s.replace(a, b)
    s = s.replace('map --old analysis/EliteDangerous64-337574.exe', 'map --old analysis/EliteDangerous64-337764.exe')
    s = s.replace('capture --exe analysis/EliteDangerous64-337574.exe', 'capture --exe analysis/EliteDangerous64-337764.exe')
    return s


edit('tools/build_diff.py', build_diff)

# ---- labels ---------------------------------------------------------------------------------------------------------
# Identity statements (refusal messages, "the build's addresses", section headings, pin headers) name the build the code
# now checks.  Phrases only, in src/: a comment that records a reading or measurement on 337574 keeps its number.
_PH = [("build 337574's", "build 337764's"), ("are not 337574's", "are not 337764's"), ("337574's RVAs", "337764's RVAs"),
       ("identity: build 337574", "identity: build 337764"), ("the slot checks (build 337574)", "the slot checks (build 337764)"),
       ("the build's addresses (337574)", "the build's addresses (337764)"), ("(Elite build 337574;", "(Elite build 337764;"),
       ("call sites on build 337574.", "call sites on build 337764."), ("RVAs on build 337574.", "RVAs on build 337764."),
       ("byte pins on build 337574.", "byte pins on build 337764."), ("slot routing on build 337574.", "slot routing on build 337764."),
       ("// build 337574, .text 0x1000", "// build 337764, .text 0x1000")]


def _phrases(s):
    for a, b in _PH:
        s = s.replace(a, b)
    return s


for _f in sorted(glob.glob('src/**/*.h', recursive=True) + glob.glob('src/**/*.cpp', recursive=True)):
    edit(_f.replace('\\', '/'), _phrases)
# light_grid_cache_core.h names these six data addresses (unmoved) in messages.
sub('src/d3d11/light_grid_cache_core.h', [('in build 337574', 'in build 337764', 6)])
sub('src/d3d11/object_probe.cpp', [('(0x5F6B985 in build 337574)', '(0x5F6B985 in build 337764)', 1)])
# The job-run thunks (0x436CC30, 0x436CCC0, 0x436CEF0, 0x436CF00 on 337574) are IDENTICAL by the map, but only
# kinematic_eval_hook.cpp takes them from retarget.py; the CPU profiler's table, its self-test and the probe's comments
# name them too.  Its self-test also holds a census sample inside the window and the call site's last byte (entry+0xF).
_THUNK = {'436cc30': '436cf90', '436ccc0': '436d020', '436cef0': '436d250', '436cf00': '436d260'}
_THUNK_RE = re.compile(r'(?<![0-9A-Fa-f])(' + '|'.join(_THUNK) + r')(?![0-9A-Fa-f])', re.I)


def _thunks(s):
    def one(m):
        new = _THUNK[m.group(1).lower()]
        return new.upper() if m.group(1).isupper() else new
    return _THUNK_RE.sub(one, s)


for _f in ('tools/cpu_profile/Stacks.cs', 'tools/cpu_profile/SelfTests.cs', 'src/d3d11/kinematic_eval_probe.cpp'):
    edit(_f, _thunks)
for _o, _n in (('0x4341FE0', '0x4342340'), ('0x4341fe0', '0x4342340'), ('0x43A8D6E', '0x43A90CE'), ('0x43A8D6F', '0x43A90CF')):
    edit('tools/cpu_profile/SelfTests.cs', lambda s: s.replace(_o, _n))

print('hand edits applied')
