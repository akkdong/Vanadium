// PerfStats.h
// Lightweight hardware-timer profiler for measuring VNC, lwIP, and LVGL bottlenecks.
// Uses Zynq 64-bit Global Timer (CPU_CLK / 2) for sub-microsecond accuracy.
//

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "AppConfig.h"

class PerfStats
{
public:
    static void reset();

    // High-resolution timestamp in Global Timer ticks
    static uint64_t nowTicks();

    // Accumulators called from instrumented hot paths
    static void addVncRecvTicks(uint64_t ticks);
    static void addFrameCbTicks(uint64_t ticks);
    static void addPresentCopyTicks(uint64_t ticks);
    static void addFlushCacheTicks(uint64_t ticks);
    static void addInflateTicks(uint64_t ticks);
    static void addPixelDecodeTicks(uint64_t ticks);
    static void addFbuWaitTicks(uint64_t ticks);
    static void addFbuRxTicks(uint64_t ticks);

    static void addEthPackets(uint32_t count);
    static void addVncRxBytes(uint32_t bytes);
    static void addVncRect(uint32_t pixels);
    static void incRectJpeg();
    static void incRectZlib();
    static void incRectFill();
    static void incVncUpdate();
    static void incFlushCount();

    // Periodically prints a breakdown line to UART when active
    static void maybeReport(bool vncActive, uint16_t vncW, uint16_t vncH);
};
