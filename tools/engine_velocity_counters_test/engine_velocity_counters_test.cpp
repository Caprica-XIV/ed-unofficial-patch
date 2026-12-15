// Portable rig for src/d3d11/engine_velocity_counters.h and its wiring in
// src/d3d11/engine_velocity.cpp (clearLocked, engineVelocityTakeWrapperCounts)
// and tools/engine_velocity_test/lifecycle_tests.h.
//
// Prevents uint64_t underflow in engineVelocityTakeWrapperCounts() when
// clearLocked() zeroes familyDraws without first folding familyDraws into
// g_substitutedBase.
//
// Windows-free: compiles with both MSVC (build.bat :rig_engine_velocity_counters_test)
// and g++ -std=c++17. Run from the repository root.
//
//   engine_velocity_counters_test --dry-run    writes nothing
//   engine_velocity_counters_test --self-test  runs all checks
#include "../../src/d3d11/engine_velocity_counters.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

using edvr::engine_velocity_detail::foldAndZeroFamilyDraws;
using edvr::engine_velocity_detail::takeWrapperCountsDelta;

namespace {

unsigned g_checks = 0;
unsigned g_failures = 0;

void check(bool ok, const char* label) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::printf("FAIL: %s\n", label);
    }
}

std::string readWhole(const char* path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

size_t countIn(const std::string& hay, const char* needle) {
    size_t count = 0;
    const size_t len = std::strlen(needle);
    for (size_t pos = hay.find(needle); pos != std::string::npos; pos = hay.find(needle, pos + len)) {
        ++count;
    }
    return count;
}

void testDrainedThenClearNoUnderflow() {
    uint64_t draws[24] = {};
    uint64_t stateCalls = 100, stateCallsTaken = 0;
    uint64_t base = 0, taken = 0;
    uint64_t dState = 0, dSub = 0;

    draws[0] = 290;
    takeWrapperCountsDelta(stateCalls, stateCallsTaken, base, draws, taken, dState, dSub);
    check(dState == 100 && dSub == 290,
          "drained then clear: initial drain reports 290 substituted draws");

    // Simulate clearLocked() on leaving the main menu / stand-down.
    foldAndZeroFamilyDraws(draws, base);
    check(draws[0] == 0 && base == 290,
          "drained then clear: foldAndZeroFamilyDraws zeroes array and preserves base");

    takeWrapperCountsDelta(stateCalls, stateCallsTaken, base, draws, taken, dState, dSub);
    check(dState == 0 && dSub == 0,
          "drained then clear: next drain is 0 (no uint64_t underflow)");
}

void testUndrainedThenClearNoLoss() {
    uint64_t draws[24] = {};
    uint64_t stateCalls = 42, stateCallsTaken = 0;
    uint64_t base = 0, taken = 0;
    uint64_t dState = 0, dSub = 0;

    draws[0] = 7;
    draws[3] = 5;
    draws[23] = 11;
    foldAndZeroFamilyDraws(draws, base);
    check(draws[0] == 0 && draws[3] == 0 && draws[23] == 0 && base == 23,
          "undrained then clear: folds every family slot (including last) before zeroing");

    takeWrapperCountsDelta(stateCalls, stateCallsTaken, base, draws, taken, dState, dSub);
    check(dState == 42 && dSub == 23,
          "undrained then clear: drain after clearLocked still sees all 23 draws");
}

void testInterleavedSummaryClearsAndDrains() {
    uint64_t draws[24] = {};
    uint64_t stateCalls = 0, stateCallsTaken = 0;
    uint64_t base = 0, taken = 0;
    uint64_t dState = 0, dSub = 0;
    uint64_t totalDrained = 0;

    // Frame 1: 12 draws, drained.
    draws[0] += 7;
    draws[1] += 5;
    stateCalls += 20;
    takeWrapperCountsDelta(stateCalls, stateCallsTaken, base, draws, taken, dState, dSub);
    totalDrained += dSub;
    check(dSub == 12 && dState == 20, "interleaved step 1: 12 draws drained");

    // Frame 2: 3 undrained draws, then clearLocked().
    draws[0] += 3;
    foldAndZeroFamilyDraws(draws, base);
    takeWrapperCountsDelta(stateCalls, stateCallsTaken, base, draws, taken, dState, dSub);
    totalDrained += dSub;
    check(dSub == 3 && dState == 0, "interleaved step 2: 3 undrained draws survive clearLocked");

    // Frame 3: 30 s summary folds and zeroes a subset, followed by new draws and another clearLocked().
    draws[2] += 10;
    base += draws[2];
    draws[2] = 0;
    draws[4] += 4;
    foldAndZeroFamilyDraws(draws, base);
    draws[5] += 6;
    stateCalls += 15;
    takeWrapperCountsDelta(stateCalls, stateCallsTaken, base, draws, taken, dState, dSub);
    totalDrained += dSub;
    check(dSub == 20 && dState == 15, "interleaved step 3: summary fold + clearLocked + post-clear draws sum cleanly");

    // Quiet clearLocked() back-to-back with no new draws.
    foldAndZeroFamilyDraws(draws, base);
    foldAndZeroFamilyDraws(draws, base);
    takeWrapperCountsDelta(stateCalls, stateCallsTaken, base, draws, taken, dState, dSub);
    totalDrained += dSub;
    check(dSub == 0 && totalDrained == 35,
          "interleaved step 4: consecutive empty clears stay at 0 and total drained equals 35");
}

void testSourceWiring() {
    const std::string cpp = readWhole("src/d3d11/engine_velocity.cpp");
    check(!cpp.empty(), "wiring: src/d3d11/engine_velocity.cpp is readable from repository root");
    if (cpp.empty()) return;

    check(cpp.find("#include \"engine_velocity_counters.h\"") != std::string::npos,
          "wiring: engine_velocity.cpp includes engine_velocity_counters.h");

    const size_t clearStart = cpp.find("void clearLocked() {");
    const size_t clearEnd = clearStart != std::string::npos ? cpp.find("\n}\n", clearStart) : std::string::npos;
    check(clearStart != std::string::npos && clearEnd != std::string::npos && clearEnd > clearStart,
          "wiring: located clearLocked() body");
    if (clearStart != std::string::npos && clearEnd != std::string::npos) {
        const std::string clearBody = cpp.substr(clearStart, clearEnd - clearStart);
        check(clearBody.find("foldAndZeroFamilyDraws(familyDraws, g_substitutedBase);") != std::string::npos,
              "wiring: clearLocked() folds familyDraws into g_substitutedBase via foldAndZeroFamilyDraws");
        check(clearBody.find("for (auto& d : familyDraws) d = 0;") == std::string::npos,
              "wiring: clearLocked() no longer zeroes familyDraws without folding");
    }

    const size_t takeStart = cpp.find("EngineVelocityWrapperCounts engineVelocityTakeWrapperCounts() noexcept {");
    const size_t takeEnd = takeStart != std::string::npos ? cpp.find("\n}\n", takeStart) : std::string::npos;
    check(takeStart != std::string::npos && takeEnd != std::string::npos && takeEnd > takeStart,
          "wiring: located engineVelocityTakeWrapperCounts() body");
    if (takeStart != std::string::npos && takeEnd != std::string::npos) {
        const std::string takeBody = cpp.substr(takeStart, takeEnd - takeStart);
        check(takeBody.find("takeWrapperCountsDelta(") != std::string::npos,
              "wiring: engineVelocityTakeWrapperCounts() delegates to takeWrapperCountsDelta");
    }

    // Preserve the exact 30 s summary fold line pinned by flat_temporal_test.cpp.
    check(countIn(cpp, "g_substitutedBase += familyDraws[f];") == 1,
          "wiring: 30 s summary preserves single g_substitutedBase += familyDraws[f] fold");

    // Verify lifecycle_tests.h exercises engineVelocityTakeWrapperCounts() across engineVelocityShutdown().
    const std::string lifecycle = readWhole("tools/engine_velocity_test/lifecycle_tests.h");
    check(!lifecycle.empty() &&
              lifecycle.find("edvr::engineVelocityTakeWrapperCounts()") != std::string::npos,
          "wiring: lifecycle_tests.h exercises engineVelocityTakeWrapperCounts() across shutdown");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::strcmp(argv[1], "--dry-run") == 0) {
        std::puts("engine_velocity_counters_test: dry-run (no device or files)");
        return 0;
    }
    if (std::strcmp(argv[1], "--self-test") != 0) return 2;

    testDrainedThenClearNoUnderflow();
    testUndrainedThenClearNoLoss();
    testInterleavedSummaryClearsAndDrains();
    testSourceWiring();

    std::printf("engine_velocity_counters_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
