// Portable rig for src/d3d11/display_refresh.h and its wiring in
// src/d3d11/perf_monitor.cpp (perfMonitorNoteSwapChain).
//
// Exercises the monitor-resolution fallback when IDXGISwapChain::GetContainingOutput
// fails (for example hr=0x887A0001 on a proxy swap chain before the window rect is
// ready): direct DXGI output first, then MonitorFromWindow on the bridged window
// (xessFgWindow) or the swap chain's OutputWindow, feeding one GetMonitorInfoW +
// EnumDisplaySettingsW readout.
//
// Windows-free: compiles with both MSVC (build.bat :rig_display_refresh_test) and
// g++ -std=c++17. Run from the repository root.
//
//   display_refresh_test --dry-run    writes nothing
//   display_refresh_test --self-test  runs all checks
#include "../../src/d3d11/display_refresh.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

using edvr::DisplayMonitorResolution;
using edvr::DisplayMonitorSource;
using edvr::resolveDisplayMonitor;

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

void testDirectSucceeds() {
    void* const kMonDirect = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1001));
    void* const kWinBridged = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2001));
    void* const kWinSwap = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2002));
    int directCalls = 0, bridgedCalls = 0, swapCalls = 0, mfwCalls = 0;

    const DisplayMonitorResolution<void*> res = resolveDisplayMonitor<void*, void*>(
        [&]() -> void* { ++directCalls; return kMonDirect; },
        [&]() -> void* { ++bridgedCalls; return kWinBridged; },
        [&]() -> void* { ++swapCalls; return kWinSwap; },
        [&](void*) -> void* { ++mfwCalls; return nullptr; });

    check(res.monitor == kMonDirect && res.source == DisplayMonitorSource::ContainingOutput,
          "direct output succeeds: returns direct monitor with ContainingOutput source");
    check(directCalls == 1 && bridgedCalls == 0 && swapCalls == 0 && mfwCalls == 0,
          "direct output succeeds: fallback callbacks are not called");
}

void testFallbackBridgedWindow() {
    void* const kWinBridged = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2010));
    void* const kWinSwap = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2020));
    void* const kMonBridged = reinterpret_cast<void*>(static_cast<uintptr_t>(0x3010));
    int directCalls = 0, bridgedCalls = 0, swapCalls = 0, mfwCalls = 0;
    void* mfwArg = nullptr;

    const DisplayMonitorResolution<void*> res = resolveDisplayMonitor<void*, void*>(
        [&]() -> void* { ++directCalls; return nullptr; },
        [&]() -> void* { ++bridgedCalls; return kWinBridged; },
        [&]() -> void* { ++swapCalls; return kWinSwap; },
        [&](void* hwnd) -> void* {
            ++mfwCalls;
            mfwArg = hwnd;
            return hwnd == kWinBridged ? kMonBridged : nullptr;
        });

    check(res.monitor == kMonBridged && res.source == DisplayMonitorSource::BridgedWindow,
          "direct fails + bridged HWND exists: resolves monitor from bridged window");
    check(directCalls == 1 && bridgedCalls == 1 && swapCalls == 0 && mfwCalls == 1 && mfwArg == kWinBridged,
          "direct fails + bridged HWND exists: prefers bridged HWND and skips swapDesc");
}

void testFallbackSwapChainWindow() {
    void* const kWinSwap = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2030));
    void* const kMonSwap = reinterpret_cast<void*>(static_cast<uintptr_t>(0x3030));
    int directCalls = 0, bridgedCalls = 0, swapCalls = 0, mfwCalls = 0;
    void* mfwArg = nullptr;

    const DisplayMonitorResolution<void*> res = resolveDisplayMonitor<void*, void*>(
        [&]() -> void* { ++directCalls; return nullptr; },
        [&]() -> void* { ++bridgedCalls; return nullptr; },
        [&]() -> void* { ++swapCalls; return kWinSwap; },
        [&](void* hwnd) -> void* {
            ++mfwCalls;
            mfwArg = hwnd;
            return hwnd == kWinSwap ? kMonSwap : nullptr;
        });

    check(res.monitor == kMonSwap && res.source == DisplayMonitorSource::SwapChainWindow,
          "direct fails + no bridged HWND + swapDesc HWND exists: resolves monitor from swap chain window");
    check(directCalls == 1 && bridgedCalls == 1 && swapCalls == 1 && mfwCalls == 1 && mfwArg == kWinSwap,
          "direct fails + no bridged HWND + swapDesc HWND exists: queries MonitorFromWindow once with swapDesc HWND");
}

void testFallbackBridgedFailsThenSwapWindowSucceeds() {
    void* const kWinBridged = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2040));
    void* const kWinSwap = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2041));
    void* const kMonSwap = reinterpret_cast<void*>(static_cast<uintptr_t>(0x3041));
    int mfwCalls = 0;

    const DisplayMonitorResolution<void*> res = resolveDisplayMonitor<void*, void*>(
        []() -> void* { return nullptr; },
        [&]() -> void* { return kWinBridged; },
        [&]() -> void* { return kWinSwap; },
        [&](void* hwnd) -> void* {
            ++mfwCalls;
            return hwnd == kWinSwap ? kMonSwap : nullptr;
        });

    check(res.monitor == kMonSwap && res.source == DisplayMonitorSource::SwapChainWindow && mfwCalls == 2,
          "bridged HWND yields null monitor: falls through to distinct swapDesc HWND");
}

void testFallbackDuplicateHwndNotRetried() {
    void* const kSameWin = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2050));
    int mfwCalls = 0;

    const DisplayMonitorResolution<void*> res = resolveDisplayMonitor<void*, void*>(
        []() -> void* { return nullptr; },
        [&]() -> void* { return kSameWin; },
        [&]() -> void* { return kSameWin; },
        [&](void*) -> void* { ++mfwCalls; return nullptr; });

    check(res.monitor == nullptr && res.source == DisplayMonitorSource::None && mfwCalls == 1,
          "swapDesc HWND equal to failed bridged HWND: does not re-query MonitorFromWindow");
}

void testAllFail() {
    int mfwCalls = 0;
    const DisplayMonitorResolution<void*> noHwnds = resolveDisplayMonitor<void*, void*>(
        []() -> void* { return nullptr; },
        []() -> void* { return nullptr; },
        []() -> void* { return nullptr; },
        [&](void*) -> void* { ++mfwCalls; return nullptr; });
    check(noHwnds.monitor == nullptr && noHwnds.source == DisplayMonitorSource::None && mfwCalls == 0,
          "all fail with null HWNDs: returns null without calling MonitorFromWindow");

    void* const kWinSwap = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2060));
    const DisplayMonitorResolution<void*> mfwNull = resolveDisplayMonitor<void*, void*>(
        []() -> void* { return nullptr; },
        []() -> void* { return nullptr; },
        [&]() -> void* { return kWinSwap; },
        [&](void*) -> void* { ++mfwCalls; return nullptr; });
    check(mfwNull.monitor == nullptr && mfwNull.source == DisplayMonitorSource::None && mfwCalls == 1,
          "all fail when MonitorFromWindow returns null: returns null and None source");
}

void testPerfMonitorWiring() {
    const std::string src = readWhole("src/d3d11/perf_monitor.cpp");
    check(!src.empty(), "wiring: src/d3d11/perf_monitor.cpp is readable from repository root");
    if (src.empty()) return;

    check(src.find("#include \"display_refresh.h\"") != std::string::npos,
          "wiring: perf_monitor.cpp includes display_refresh.h");

    const size_t fnStart = src.find("void perfMonitorNoteSwapChain(IDXGISwapChain* swap)");
    const size_t fnEnd = fnStart != std::string::npos ? src.find("\nvoid perfMonitorLastDropLine(", fnStart) : std::string::npos;
    check(fnStart != std::string::npos && fnEnd != std::string::npos && fnEnd > fnStart,
          "wiring: located perfMonitorNoteSwapChain body");
    if (fnStart == std::string::npos || fnEnd == std::string::npos) return;

    const std::string fn = src.substr(fnStart, fnEnd - fnStart);
    const size_t resolvePos = fn.find("resolveDisplayMonitor<HMONITOR, HWND>(");
    const size_t failLogPos = fn.find("perf: display refresh not read:");
    const size_t monitorInfoPos = fn.find("GetMonitorInfoW(resolved.monitor");

    check(resolvePos != std::string::npos,
          "wiring: perfMonitorNoteSwapChain resolves monitor via resolveDisplayMonitor");
    check(fn.find("xessFgWindow()") != std::string::npos &&
              fn.find("swap->GetDesc(&swapDesc)") != std::string::npos &&
              fn.find("MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)") != std::string::npos,
          "wiring: fallback prefers xessFgWindow, then swap->GetDesc OutputWindow, via MonitorFromWindow");
    check(countIn(fn, "GetMonitorInfoW(") == 1 && countIn(fn, "EnumDisplaySettingsW(") == 1,
          "wiring: single GetMonitorInfoW + EnumDisplaySettingsW readout (one owner)");
    check(failLogPos != std::string::npos && monitorInfoPos != std::string::npos &&
              resolvePos < failLogPos && failLogPos < monitorInfoPos &&
              fn.find("if (!resolved.monitor)") != std::string::npos,
          "wiring: failure note logs only when both GetContainingOutput and MonitorFromWindow fail");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    if (std::strcmp(argv[1], "--dry-run") == 0) {
        std::puts("display_refresh_test: dry-run (no device or files)");
        return 0;
    }
    if (std::strcmp(argv[1], "--self-test") != 0) return 2;

    testDirectSucceeds();
    testFallbackBridgedWindow();
    testFallbackSwapChainWindow();
    testFallbackBridgedFailsThenSwapWindowSucceeds();
    testFallbackDuplicateHwndNotRetried();
    testAllFail();
    testPerfMonitorWiring();

    std::printf("display_refresh_test: %u checks, %u failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
