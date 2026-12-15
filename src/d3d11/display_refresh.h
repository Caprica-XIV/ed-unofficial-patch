// Pure display-monitor resolution for perfMonitorNoteSwapChain (perf_monitor.cpp).
// Header-only, Windows-free so tools/display_refresh_test compiles and runs
// directly on both Windows and Linux.
#pragma once

#include <cstdint>

namespace edvr {

enum class DisplayMonitorSource : uint8_t {
    None = 0,
    ContainingOutput = 1,
    BridgedWindow = 2,
    SwapChainWindow = 3,
};

template <typename MonitorHandle>
struct DisplayMonitorResolution {
    MonitorHandle        monitor{};
    DisplayMonitorSource source = DisplayMonitorSource::None;
};

// Resolves the display monitor for a swap chain:
//   1. Direct DXGI output query (GetContainingOutput -> GetDesc -> Monitor).
//   2. Fallback to MonitorFromWindow on the bridged real window (xessFgWindow),
//      when non-null.
//   3. Fallback to MonitorFromWindow on the swap chain's OutputWindow
//      (GetDesc -> OutputWindow), when earlier steps did not yield a monitor.
template <typename MonitorHandle, typename WindowHandle,
          typename DirectFn, typename BridgedWindowFn, typename SwapWindowFn,
          typename MonitorFromWindowFn>
inline DisplayMonitorResolution<MonitorHandle> resolveDisplayMonitor(
    DirectFn&& queryDirectMonitor,
    BridgedWindowFn&& queryBridgedWindow,
    SwapWindowFn&& querySwapWindow,
    MonitorFromWindowFn&& monitorFromWindow) {
    if (const MonitorHandle direct = queryDirectMonitor()) {
        return {direct, DisplayMonitorSource::ContainingOutput};
    }
    const WindowHandle bridged = queryBridgedWindow();
    if (bridged) {
        if (const MonitorHandle mon = monitorFromWindow(bridged)) {
            return {mon, DisplayMonitorSource::BridgedWindow};
        }
    }
    const WindowHandle swapWin = querySwapWindow();
    if (swapWin && swapWin != bridged) {
        if (const MonitorHandle mon = monitorFromWindow(swapWin)) {
            return {mon, DisplayMonitorSource::SwapChainWindow};
        }
    }
    return {MonitorHandle{}, DisplayMonitorSource::None};
}

}  // namespace edvr
