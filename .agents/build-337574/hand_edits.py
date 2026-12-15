"""The edits after retarget.py --apply and pins.py --apply-new that no map can make (agent material, 2026-12-15):
the 11 Python Oculus fingerprints (tools/elite_oculus.py), the outer builder body hash, and build_diff.py's seed list.
Each edit asserts it applies exactly once.  Run from the repository root."""
import json, sys, time
sys.path.insert(0, '.agents/build-337574')
import confirmed

FP = """91E2F2DF149D1117 04B53B02306A8E0C
DA0816CA7FE90B90 4A644ECA6A9C2ED1
AEDFF0F0C66A22E9 7E6536E7A157DCBC
82E4C8D5F6E6A87A A0AC49075CF3E4AD
02D2BCBA5556B61F 8432540FDA3F5208
6E19FB1836E9272E DE0FF1AAF04ABA08
D5BA33B698DDFA98 3DCD1D2762343D11
AA60542763089E73 CED68ED3231AEDFF
55EC3D8C300060E8 567092CE78E77768
DAB65074C932818F 9CA580FE8F0A0DB5
487C472D6A228AAA 9642FE95D4137725"""


def edit(path, fn):
    with open(path, encoding='utf-8', newline='') as fh:
        old = fh.read()
    s = fn(old)
    if s != old:
        for attempt in range(20):   # Windows now and then refuses an open for write ("Invalid argument") while a scanner holds the file
            try:
                with open(path, 'w', encoding='utf-8', newline='') as fh:
                    fh.write(s)
                break
            except OSError:
                if attempt == 19:
                    raise
                time.sleep(0.5)


# tools/hook_signatures.py: its self-test fixtures are synthetic addresses, not the game's; the retarget mapped them and broke the self-test.
# Put the file back and change only the usage example's executable name.
import subprocess
subprocess.run(['git', 'checkout', 'HEAD', '--', 'tools/hook_signatures.py'], check=True)
edit('tools/hook_signatures.py', lambda s: s.replace('analysis/EliteDangerous64-337337.exe ^', 'analysis/EliteDangerous64-337574.exe ^', 1))


def once(s, a, b):
    assert s.count(a) == 1, a
    return s.replace(a, b)


def fingerprints(s):
    for l in FP.split('\n'):
        o, n = l.split()
        s = once(s, '0x' + o, '0x' + n)
    return s


# outer builder body: FNV-1a-64 over [base+5, base+0xCB6) at 0x4341F00 (337337: 0x4341C20 = 0xD6C5AA0A02207727)
edit('tools/elite_oculus.py', fingerprints)
edit('src/d3d11/kinematic_eval_hook.cpp', lambda s: s if 'outerHash!=0xE9BAC905F020A321ull' in s else once(s, 'outerHash!=0xD6C5AA0A02207727ull', 'outerHash!=0xE9BAC905F020A321ull'))   # pins.py applies it when its spec covers [5, 0xCB6)

conf, _, _, _ = confirmed.build()


def build_diff(s):
    for rva in (0x439C820, 0x43BEC40, 0x43AF1A0, 0x43ADBA0, 0x4341C20, 0x43A8840, 0x439F860, 0x37117F0, 0x43DBA8E, 0x43DBB0F,
                0x4D2F150, 0x4D33990, 0x43DB010, 0x4342E90, 0x4E4610, 0x4E43F0):
        s = once(s, '"rva": 0x%X,' % rva, '"rva": 0x%X,' % conf.get(rva, rva))
    s = once(s, "capture --exe analysis/EliteDangerous64-337337.exe", "capture --exe analysis/EliteDangerous64-337574.exe")
    s = once(s, "334473 to 334925 and 334925 to 337337 steps ran the same way with --rvas-file\nand --seed (.agents/build-334925/, .agents/build-337337/):",
             "334473 to 334925, 334925 to 337337 and 337337 to 337574 steps ran the same way with --rvas-file\nand --seed (.agents/build-334925/, .agents/build-337337/, .agents/build-337574/):")
    s = once(s, "build 337337), so --old must be that build;", "build 337574), so --old must be that build;")
    s = once(s, "map --old analysis/EliteDangerous64-337337.exe", "map --old analysis/EliteDangerous64-337574.exe")
    s = once(s, "2026-12-09 (.agents/build-337337/; the bucket builder grew 0xC96 -> 0xCB6 bytes).",
             "2026-12-09 (.agents/build-337337/; the bucket builder grew 0xC96 -> 0xCB6 bytes), and to build 337574 on\n"
             "# 2026-12-15 (.agents/build-337574/; every target maps RELOC-ONLY or IDENTICAL, unit lengths unchanged).")
    return s


edit('tools/build_diff.py', build_diff)


def lines(path, edits):
    """edits: (line, old, new); the line is a hint (development moves lines): the nearest line within 600 that holds `old` once is edited."""
    def fn(s):
        ls = s.split('\n')
        for n, a, b in edits:
            cands = sorted((abs(i + 1 - n), i) for i, l in enumerate(ls) if l.count(a) == 1 and abs(i + 1 - n) <= 600)
            if not cands:
                assert any(b in l for l in ls[max(0, n - 601):n + 600]), (path, n, a)   # retarget.py already placed it
                continue
            i = cands[0][1]
            ls[i] = ls[i].replace(a, b)
        return '\n'.join(ls)
    edit(path, fn)


# Labels of addresses that did not move: the address is as true on 337574 as it was on 337337, and the message names the build.
lines('src/d3d11/light_grid_cache_core.h', [(n, 'in build 337337', 'in build 337574') for n in range(65, 71)])
lines('src/d3d11/object_probe.cpp', [(274, 'in build 337337', 'in build 337574')])
# The scheduler probe's note on the .text end: the virtual size is read from the 337574 header (0x4E62B5E).
lines('src/d3d11/scheduler_stack_probe.h', [(133, 'build 337337', 'build 337574')])
# Addresses written as bare hex (no 0x) in comments and one log message: the primary rigid emit, the typed clear, the capture's renderer,
# the list merge and the item constructor, each at its 337574 placement from confirmed.py.
lines('src/d3d11/engine_velocity.h', [(21, 'rigid 4341940', 'rigid 4341C20')])
lines('src/d3d11/engine_velocity.cpp', [(3204, 'producer 4341940', 'producer 4341C20')])
lines('src/d3d11/engine_velocity_emit.h', [(34, 'PRIMARY 4341940', 'PRIMARY 4341C20'),
                                           (36, 'Verified 3684630 clear', 'Verified 36F3B30 clear')])
lines('src/d3d11/engine_velocity_primary_copy.h', [(713, '3684630 frees', '36F3B30 frees')])   # 3684630 is a 334925 value: 337337 0x36F2390, 337574 0x36F3B30
lines('src/d3d11/flat_stationary_camera_capture.cpp', [(32, '2874290 is', '28BA910 is')])   # a 334925 value: 337337 0x28B9EB0, 337574 0x28BA910

# Byte pins that hold a rel32 or a rip-relative displacement: the address map moves the RVA beside them, not the bytes. Found by pin_tables.py and
# byte_arrays.py (each pin read from the 337574 exe), then fixed here with the exe's bytes.
def sub(path, pairs):
    def fn(s):
        for a, b, n in pairs:
            if s.count(a) == 0 and s.count(b) >= 1:
                continue
            assert s.count(a) == n, (path, a, s.count(a))
            s = s.replace(a, b)
        return s
    edit(path, fn)

sub('src/d3d11/carrier_door_occlusion_core.h', [
    ('{0xE8, 0x9F, 0x61, 0x53, 0xFE}', '{0xE8, 0x1F, 0x69, 0x53, 0xFE}', 1),
    ('{0xE8, 0x4E, 0x56, 0x53, 0xFE}', '{0xE8, 0xCE, 0x5D, 0x53, 0xFE}', 1),
    ('{0xE8, 0xD8, 0x0D, 0x59, 0xFE}', '{0xE8, 0x58, 0x15, 0x59, 0xFE}', 1),
    ('// Verified prologues and call sites on build 337337.', '// Verified prologues and call sites on build 337574.', 1)])
sub('src/d3d11/native_on_foot.cpp', [
    ('{0x48, 0x8B, 0x4E, 0x60, 0xE8, 0xF7, 0x89, 0x98, 0x02}', '{0x48, 0x8B, 0x4E, 0x60, 0xE8, 0xD7, 0x83, 0x98, 0x02}', 1),
    ('original rel32 (0x02989457 on 337574)', 'original rel32 (0x029883D7 on 337574)', 1)])
sub('src/d3d11/native_on_foot_core.h', [
    ('0xE8, 0x0B, 0x95, 0x6E, 0x01, 0x80, 0x7F', '0xE8, 0x2B, 0xA3, 0x6E, 0x01, 0x80, 0x7F', 2),
    ('0x48, 0x8B, 0x05, 0x5E, 0xC1, 0x51, 0x04}', '0x48, 0x8B, 0x05, 0x5E, 0xB8, 0x51, 0x04}', 1),
    ('0x48, 0x8B, 0x05, 0xAE, 0xC7, 0x51, 0x04,', '0x48, 0x8B, 0x05, 0xAE, 0xBE, 0x51, 0x04,', 1)])
sub('tools/carrier_door_occlusion_test/carrier_door_occlusion_test.cpp', [
    ('"0x28D2150"', '"0x28D2BB0"', 1),
    ('Synthetic TestBox (0x28D2150)', 'Synthetic TestBox (0x28D2BB0)', 1),
    ('calls (0x28D2BB0 + 27 + (-811)) = 0x28D28A0!', 'calls (0x28D3610 + 27 + (-811)) = 0x28D3300!', 1),
    ('And at 0x28D28A0 (synthetic', 'And at 0x28D3300 (synthetic', 1),
    ('synthetic TestAABB at 0x28D28A0', 'synthetic TestAABB at 0x28D3300', 1),
    ('call 0x28D28A0', 'call 0x28D3300', 1),
    ('base + 0x28D28A0u', 'base + 0x28D3300u', 1),
    ('commit(0x4341000u, 0x1000u, PAGE_READWRITE)', 'commit(0x4342000u, 0x1000u, PAGE_READWRITE)', 1)])
sub('tools/ui_quality_test/ui_quality_test.cpp', [('uiPanelDisp(0x144600BEBull, 0x144E8FB68ull', 'uiPanelDisp(0x144600ECBull, 0x144E8FB68ull', 1)])   # the init site's next-instruction VA
# PR 356's VR right-eye occlusion fix (development, after 337337's retarget): every RVA is mapped by retarget.py; the three pins that hold a
# displacement (site 1's flag compare, the two TestSphere calls) take the exe's bytes; its 14 pins were read against the 337574 exe
# (agent material, 2026-12-15: all 14 match), so its comments now name 337574.
import re as _re
sub('src/d3d11/vr_occlusion_eye_core.h', [
    ('0x80, 0x3D, 0xAA, 0x03, 0x91, 0x02,', '0x80, 0x3D, 0x0A, 0xEC, 0x90, 0x02,', 1),
    ('0xE8, 0x27, 0x21, 0x29, 0xFF,', '0xE8, 0xE7, 0x13, 0x29, 0xFF,', 1),
    ('0xE8, 0x14, 0xA9, 0x28, 0xFF,', '0xE8, 0xD4, 0x9B, 0x28, 0xFF,', 1)])
for _f in ('src/d3d11/vr_occlusion_eye_core.h', 'src/d3d11/vr_occlusion_eye_hook.h', 'src/d3d11/vr_occlusion_eye_hook.cpp',
           'tools/vr_occlusion_eye_test/vr_occlusion_eye_test.cpp'):
    edit(_f, lambda s: _re.sub(r'(?i)(build[ -])337337(?!\.md)', lambda m: m.group(1) + '337574', s))
# Identity statements (refusal messages, "the build's addresses", section headings) that still named 337337 after the retarget: the code
# they describe now checks 337574.  Phrases only, in src/: a comment that records a reading or measurement on 337337 keeps its number.
import glob as _glob
_PH = [("build 337337's", "build 337574's"), ("are not 337337's", "are not 337574's"), ("337337's RVAs", "337574's RVAs"),
       ("identity: build 337337", "identity: build 337574"), ("the pose walk and the slot checks (build 337337)", "the pose walk and the slot checks (build 337574)"),
       ("the build's addresses (337337)", "the build's addresses (337574)")]
def _phrases(s):
    for a, b in _PH:
        s = s.replace(a, b)
    return s
for _f in sorted(_glob.glob('src/**/*.h', recursive=True) + _glob.glob('src/**/*.cpp', recursive=True)):
    edit(_f, _phrases)
# The job-run thunks (0x436C950, 0x436C9E0, 0x436CC20, 0x436CC10 on 337337) are IDENTICAL by the map but kinematic_eval_hook.cpp is the only file retarget.py
# lets move them; the CPU profiler's RVA table, its self-test and the probe's comments name them too.  A census sample at 0x4341D00 lay inside the
# old census window [0x4341C20, +0x1000) and is 0x4341FE0 in the new one; the call-site window's last included byte is entry+0xF.
_THUNK = {'436c950': '436cc30', '436c9e0': '436ccc0', '436cc20': '436cf00', '436cc10': '436cef0'}
_THUNK_RE = _re.compile(r'(?<![0-9A-Fa-f])(' + '|'.join(_THUNK) + r')(?![0-9A-Fa-f])', _re.I)
def _thunks(s):
    def one(m):
        new = _THUNK[m.group(1).lower()]
        return new.upper() if m.group(1).isupper() else new   # the original's case: 436C950 or 436c950
    return _THUNK_RE.sub(one, s)
for _f in ('tools/cpu_profile/Stacks.cs', 'tools/cpu_profile/SelfTests.cs', 'src/d3d11/kinematic_eval_probe.cpp'):
    edit(_f, _thunks)
sub('tools/cpu_profile/SelfTests.cs', [
    ('0x4341D00', '0x4341FE0', 3), ('0x4341d00', '0x4341fe0', 2),
    ('Matches("call_site_43a8d5f", 0x431DE8E)', 'Matches("call_site_43a8d5f", 0x43A8D6E)', 1),
    ('!Matches("call_site_43a8d5f", 0x431DE8F)', '!Matches("call_site_43a8d5f", 0x43A8D6F)', 1)])
# light_grid_cache_core.h analyses build 334925; its bare-hex RVAs are of mixed ancestry (58Bxxx 334925, 58Dxxx..58Exxx an earlier arc's), so
# retarget.py's bare-hex pass made inverted ranges: put back what development has.  (0x-prefixed ones stay as retargeted.)
_LG = {'58DDD4': '58DD34', '58E7D7': '58E737', '58E76B': '58E6CB', '58DFE4': '58DF44', '58E42F': '58E38F', '58DB98': '58DAF8', '4F4AA5': '4F4A05'}
def _lg(s):
    for new, old in _LG.items():
        s = _re.sub(r'(?<![0-9A-Za-z_])' + new + r'(?![0-9A-Za-z_])', old, s)
    return s
edit('src/d3d11/light_grid_cache_core.h', _lg)
subprocess.run([sys.executable, '-I', '-B', '.agents/build-337574/pin_tables.py', '--fix'], check=True)   # native_on_foot_f87.h's two stale pins
print('hand edits applied')
