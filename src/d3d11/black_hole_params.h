// The black hole's own look (black_hole.cpp): how bright, how large and how
// hot its accretion disk is, how close to the shadow it reaches, and its halo.
//
// From the game's journal: the system's Scan events give the hole's mass and
// rotation period and the stars around it. The companion's wind (by spectral
// type and luminosity class, falling off as the square of the separation) or
// its overflow of the Roche lobe (Eggleton) sets the feeding, and so the
// disk's brightness, size and colour (the outer disk, lit by that star and
// fed by its gas, takes its colour); the spin (from the rotation period, the
// horizon's angular velocity) sets the innermost stable orbit, where the disk
// starts.
//
// The game's real holes (V404 Cygni, Cygnus X-1, Sagittarius A* and nine
// more, matched by the hole's name) take the literature's mass, spin,
// companion and orbit instead of the game's placeholders, the transients in a
// moderate outburst (experimental.black_hole_real_data, on by default).
//
// A hotkey (experimental.black_hole_preset_key, none by default) steps through test presets of
// known holes, real ones and the game's own (EDSM's published values), then
// back to the journal: a look can be tried without flying there. The hole's
// size on the sky stays the game's.
//
// The file work is on a worker thread of its own, started by the first tick;
// the tick takes its results with a try-lock and never waits.
#pragma once

#include <cstdint>

namespace edvr {

struct BlackHoleLook {
    bool valid = false;     // false: the shader keeps its built-in values
    float gain = 0, rin = 0, rout = 0, hue = 1, halo = 0;
    float tIn = 0;          // the inner edge's temperature, K: the disk's colour as a blackbody
    float jet = 0;          // the polar jets' brightness: the spin and the feeding (0 none)
    float corona = 0;       // the hot gas around the disk, its glow
    float donorT = 0;       // the feeding star's surface temperature, K: the outer disk's colour (0: no feeding star)
    float clock = 1;        // the gas's pace: the inner edge turns once in 4 s / clock, 4 s (M / 10 suns)^1/4
    float axis[3] = {0, 0, 0};   // the disk's axis in the sky-fixed star layer space, one of its own for each hole (0: the shader's)
    float holeRadius = 0;   // the game's radius of the hole on screen, m (the journal's): its distance is holeRadius / theta
    float donorTint = 0;    // how much of the outer disk takes it (experimental.black_hole_donor_tint; read every frame, not in revision)
    float fog = 1;          // the corona's share in force: thin in supercruise, whole in normal flight (eased; not in revision)
    uint32_t revision = 0;  // changes whenever the values above do (fog excepted)
};

// Once a frame, from the render thread, while the lens draws: polls the
// hotkey, takes the worker's newest result, and returns the look in force.
const BlackHoleLook& blackHoleLookTick();

// Stops the worker (without waiting) and forgets the state.
void blackHoleLookShutdown();

}  // namespace edvr
