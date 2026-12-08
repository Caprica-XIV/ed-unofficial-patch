#pragma once
// Black hole lens replacement (proof of concept, CapricaXIV fork).
//
// Elite draws a black hole's lens as a sphere mesh per eye, into that eye's HDR
// target, with VS 4D516EF05C68FFA5 / PS 147E748F4CD3AE9A (a 9216-index single
// instance DrawIndexed): a bump-mapped fake refraction of the system's sky
// texture. Identified and disassembled on 2026-12-08 (NOTES-faisabilite-VR.md
// at the workspace root). Because the game draws it once per eye with that
// eye's projection and depth, swapping its pixel shader is correct in VR by
// construction.
//
// experimental.black_hole_lens = off | tint
//   off   the game's own shader (default)
//   tint  a deliberately visible test shader: proves the hook in both eyes
// experimental.black_hole_hlsl = <full path to a .hlsl file> (optional)
//   when set and readable, that file replaces the built-in shader text and is
//   recompiled whenever it changes on disk (checked about once a second), so the
//   look can be iterated in game without rebuilding the DLL.
#include <cstdint>
struct ID3D11DeviceContext;
namespace edvr {
class Config;
void blackHoleConfigure(Config&);
namespace detail { extern bool g_blackHoleOn; }
// Configured to act at all (the draw gate asks this once a frame).
inline bool blackHoleWantsDraws() { return detail::g_blackHoleOn; }
// The draw shape, asked inline before the hash test. The index count is NOT
// part of it: the sphere has distance LODs (9216 and 36864 indices seen on
// 2026-12-08), so the two shader hashes identify the draw.
inline bool blackHoleShape(char kind, uint32_t count, uint32_t instances) {
    return kind == 'X' && count >= 192 && instances == 1;
}
bool blackHoleMatches(char kind, uint32_t count, uint32_t instances);
void blackHoleBegin(ID3D11DeviceContext*);
void blackHoleEnd(ID3D11DeviceContext*);
void blackHoleShutdown();
}
