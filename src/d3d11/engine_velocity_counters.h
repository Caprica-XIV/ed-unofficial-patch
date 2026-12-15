// Pure substituted-draw and state-call wrapper-counter accounting shared by
// engine_velocity.cpp (clearLocked, engineVelocityTakeWrapperCounts) and
// tools/engine_velocity_counters_test. Header-only and Windows-free.
#pragma once

#include <cstddef>
#include <cstdint>

namespace edvr::engine_velocity_detail {

// Fold every per-family draw count into base before zeroing the array so a
// subsequent drain never observes a lower cumulative total (uint64_t underflow)
// or drops undrained draws.
template <size_t N>
inline void foldAndZeroFamilyDraws(uint64_t (&draws)[N], uint64_t& base) noexcept {
    for (uint64_t& d : draws) {
        base += d;
        d = 0;
    }
}

// Drain state-call and substituted-draw deltas since the previous drain.
// Cumulative substituted draws equal substitutedBase + sum(draws).
template <size_t N>
inline void takeWrapperCountsDelta(uint64_t stateCalls,
                                   uint64_t& stateCallsTaken,
                                   uint64_t substitutedBase,
                                   const uint64_t (&draws)[N],
                                   uint64_t& substitutedTaken,
                                   uint64_t& outStateCalls,
                                   uint64_t& outSubstitutedDraws) noexcept {
    outStateCalls = stateCalls - stateCallsTaken;
    stateCallsTaken = stateCalls;
    uint64_t substituted = substitutedBase;
    for (uint64_t n : draws) substituted += n;
    outSubstitutedDraws = substituted - substitutedTaken;
    substitutedTaken = substituted;
}

}  // namespace edvr::engine_velocity_detail
