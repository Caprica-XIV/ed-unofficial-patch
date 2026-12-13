#pragma once
// Black hole rendering (proof of concept, CapricaXIV fork).
//
// Elite draws no black hole: its starfield vertex shaders (VS 538F3A41816B4707
// and C0B1ABC2A17BF31B, 12-vertex instanced billboards) pull the background
// stars towards up to two lens slots in the global constants, VS b1 registers
// 74 and 75 (direction xyz, strength w), radii in 77.x / 78.x, falloff in 84.
// Found 2026-12-08 by disassembling every dumped shader; an earlier guess, the
// sphere VS 4D516EF05C68FFA5 / PS 147E748F4CD3AE9A, turned out to be the
// companion star's surface (NOTES-faisabilite-VR.md at the workspace root).
//
// So nothing is replaced: after the game's main starfield draw (VS
// C0B1ABC2A17BF31B) in each eye target, a draw of our own is issued with the
// game's constants, so it lands where the game's lens is, per eye, behind the
// cockpit (the stars' depth test) -- straight away, or after the companion
// star's passes when the star is drawn in that eye (blackHoleAfterDraw).
//
// experimental.black_hole_lens = off | shadow | marker
//   off     nothing drawn (default)
//   shadow  each hole's shadow at its true angular size for the distance,
//           opaque black, with a thin photon ring and a faint halo
//   marker  a test disc on each active lens slot (slot 0 magenta, slot 1 cyan),
//           with a white rim and centre cross, sized by the hole's angle,
//           plus a log of the lens registers four times a second
// experimental.black_hole_hlsl = <full path to a .hlsl file> (optional)
//   replaces the built-in shader text (entries vs_main and ps_main) and is
//   recompiled whenever it changes on disk (checked about once a second).
#include <cstdint>
struct ID3D11DeviceContext;
namespace edvr {
class Config;
// The runtime's own DrawInstanced, past every hook (vscreen.cpp passes it).
using BlackHoleDrawInstanced = void(__stdcall*)(ID3D11DeviceContext*, unsigned, unsigned, unsigned, unsigned);
void blackHoleConfigure(Config&);
namespace detail { extern bool g_blackHoleOn; }
// Configured to act at all (the draw gate asks this once a frame).
inline bool blackHoleWantsDraws() { return detail::g_blackHoleOn; }
// The draw shape, asked inline before the hash test: the main starfield layer
// (VS C0B1ABC2A17BF31B) is a 12-vertex instanced draw, one instance a star
// (5246 seen).
inline bool blackHoleShape(char kind, uint32_t count, uint32_t instances) {
    return kind == 'N' && count == 12 && instances >= 1;
}
bool blackHoleMatches(char kind, uint32_t count, uint32_t instances);
void blackHoleBegin(ID3D11DeviceContext*);
// `frame` is the frame in progress (g_state->frameCounter).
void blackHoleEnd(ID3D11DeviceContext*, BlackHoleDrawInstanced draw, uint64_t frame);
// The companion star is drawn after the starfield, so it would cover the
// shadow. While an eye waits for its draw, every eye draw is offered here:
// the star's own passes (flat_star_glow_math.h's pairs) are counted, and the
// draw is issued after the one that was the last in that eye last frame,
// with copies of the starfield's constants and depth state.
namespace detail { extern bool g_blackHoleWaiting; }
inline bool blackHoleWaiting() { return detail::g_blackHoleWaiting; }
// Issues the draw just offered once more, with the game's own arguments and
// whatever state is bound at the call (vscreen.cpp's pureDrawReissue).
using BlackHoleReplay = void (*)(ID3D11DeviceContext*);
// `replay` repeats the star's surface pass into a layer of the black hole's
// own, without the star's cut-out for nearer things: the star a bent ray sees
// behind a ship or the cockpit.
void blackHoleAfterDraw(ID3D11DeviceContext*, BlackHoleDrawInstanced draw, uint64_t frame, BlackHoleReplay replay);
// One of the game's sky layers (the starfield, its instanced layer, the
// galaxy's glow: the draws whose lens the black hole switches off), right
// after the game's own issue, its state (the lens-free b1 included) still
// bound: `replay` draws it again into the eye's whole-sky layer, with nothing
// nearer in front, which the bent sky reads.
void blackHoleSkyDrawn(ID3D11DeviceContext*, uint64_t frame, BlackHoleReplay replay);
// The game's vertex shader of a particle billboard draw, noted before the billboard fix swaps in its own: the next
// blackHoleAfterDraw tells the star's solar flares by it, and a flare over a hole this frame is drawn into a layer of
// its own, added back through the lens once the flares' run is over.
void blackHoleNoteParticleVs(ID3D11DeviceContext* ctx, uint64_t vs, uint64_t frame);
// The billboard fix's End for that draw: the eye's targets back if the flare went into the layer.
void blackHoleParticleDrawn(ID3D11DeviceContext* ctx);
// Round the game's own issue of a draw while the black hole waits (vscreen): a far draw listed in
// experimental.black_hole_far_draws that lands in an eye after the hole goes into the flare layer, like
// the solar flares, and the eye's targets come back once it is issued.
void blackHoleBeforeDraw(ID3D11DeviceContext* ctx, uint64_t frame);
void blackHoleDrawIssued(ID3D11DeviceContext* ctx);
// The same before an indirect draw (vscreen), which no other black hole path sees; blackHoleDrawIssued after it.
void blackHoleBeforeIndirect(ID3D11DeviceContext* ctx, uint64_t frame);
// The game's own lens switched off in its sky layers' draws (eye targets,
// shadow mode), so the bent sky lenses an unbent sky. Asked per eye draw.
bool blackHoleUnlensMatches();
void blackHoleUnlensBegin(ID3D11DeviceContext*);
void blackHoleUnlensEnd(ID3D11DeviceContext*);
void blackHoleShutdown();
}
