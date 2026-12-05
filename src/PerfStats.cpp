// PerfStats.cpp
// Lightweight hardware-timer profiler implementation for Zynq-7000 bare-metal.
//

#include "PerfStats.h"
#include "DisplayDriver.h"

#include <string.h>

extern "C" {
#include "xparameters.h"
#include "xil_printf.h"
}

namespace {

struct PerfWindow
{
    uint32_t windowStartMs;
    uint64_t windowStartTicks;
    uint64_t vncRecvTicks;
    uint64_t frameCbTicks;
    uint64_t presentCopyTicks;
    uint64_t flushCacheTicks;
    uint64_t inflateTicks;
    uint64_t pixelDecodeTicks;
    uint64_t fbuWaitTicks;
    uint64_t fbuRxTicks;

    uint32_t ethPackets;
    uint32_t vncRxBytes;
    uint32_t vncRects;
    uint32_t rectJpeg;
    uint32_t rectZlib;
    uint32_t rectFill;
    uint64_t vncDirtyPixels;
    uint32_t vncUpdates;
    uint32_t flushCount;
};

static PerfWindow s_win;
static bool s_initialized = false;

static uint32_t ticksToMs(uint64_t ticks)
{
    const uint64_t ticksPerMs = static_cast<uint64_t>(XPAR_CPU_CORTEXA9_0_CPU_CLK_FREQ_HZ) / 2000ULL;
    return static_cast<uint32_t>(ticks / ticksPerMs);
}

} // anonymous namespace

uint64_t PerfStats::nowTicks()
{
    return DisplayDriver::getGlobalTimerCount();
}

void PerfStats::reset()
{
    memset(&s_win, 0, sizeof(s_win));
    s_win.windowStartMs    = DisplayDriver::getTicksMs();
    s_win.windowStartTicks = nowTicks();
    s_initialized = true;
}

void PerfStats::addVncRecvTicks(uint64_t ticks)     { s_win.vncRecvTicks     += ticks; }
void PerfStats::addFrameCbTicks(uint64_t ticks)     { s_win.frameCbTicks     += ticks; }
void PerfStats::addPresentCopyTicks(uint64_t ticks) { s_win.presentCopyTicks += ticks; }
void PerfStats::addFlushCacheTicks(uint64_t ticks)  { s_win.flushCacheTicks  += ticks; }
void PerfStats::addInflateTicks(uint64_t ticks)     { s_win.inflateTicks     += ticks; }
void PerfStats::addPixelDecodeTicks(uint64_t ticks) { s_win.pixelDecodeTicks += ticks; }
void PerfStats::addFbuWaitTicks(uint64_t ticks)     { s_win.fbuWaitTicks     += ticks; }
void PerfStats::addFbuRxTicks(uint64_t ticks)       { s_win.fbuRxTicks       += ticks; }

void PerfStats::addEthPackets(uint32_t count)       { s_win.ethPackets       += count; }
void PerfStats::addVncRxBytes(uint32_t bytes)       { s_win.vncRxBytes       += bytes; }
void PerfStats::addVncRect(uint32_t pixels)
{
    s_win.vncRects++;
    s_win.vncDirtyPixels += pixels;
}
void PerfStats::incRectJpeg()                       { s_win.rectJpeg++; }
void PerfStats::incRectZlib()                       { s_win.rectZlib++; }
void PerfStats::incRectFill()                       { s_win.rectFill++; }
void PerfStats::incVncUpdate()                      { s_win.vncUpdates++; }
void PerfStats::incFlushCount()                     { s_win.flushCount++; }

void PerfStats::maybeReport(bool vncActive, uint16_t vncW, uint16_t vncH)
{
#if APP_ENABLE_PERF_STATS
    if (!s_initialized)
    {
        reset();
        return;
    }

    // Fast RAM check using 1ms SCU timer tick to avoid MMIO reads in idle loops
    if ((DisplayDriver::getTicksMs() - s_win.windowStartMs) < APP_PERF_REPORT_INTERVAL_MS)
        return;

    uint64_t now = nowTicks();
    uint32_t elapsedMs = ticksToMs(now - s_win.windowStartTicks);
    if (elapsedMs == 0)
        elapsedMs = 1;

    if (vncActive || s_win.vncRxBytes > 0 || s_win.vncUpdates > 0)
    {
        uint32_t recvMs    = ticksToMs(s_win.vncRecvTicks);
        uint32_t frameCbMs = ticksToMs(s_win.frameCbTicks);
        uint32_t copyMs    = ticksToMs(s_win.presentCopyTicks);
        uint32_t cacheMs   = ticksToMs(s_win.flushCacheTicks);
        uint32_t inflateMs = ticksToMs(s_win.inflateTicks);
        uint32_t pxMs      = ticksToMs(s_win.pixelDecodeTicks);
        uint32_t fbuWaitMs = ticksToMs(s_win.fbuWaitTicks);
        uint32_t fbuRxMs   = ticksToMs(s_win.fbuRxTicks);

        uint32_t subMs     = inflateMs + pxMs + frameCbMs;
        uint32_t rxCopyMs  = (recvMs > subMs) ? (recvMs - subMs) : 0U;
        uint32_t dispMs    = copyMs + cacheMs;
        uint32_t activeMs  = rxCopyMs + inflateMs + pxMs + dispMs;
        uint32_t cpuPct    = (activeMs * 100U) / elapsedMs;
        if (cpuPct > 100U) cpuPct = 100U;

        // Compute tenths of FPS and KB/s using integer math (xil_printf has no %f)
        uint32_t vncFps10  = (s_win.vncUpdates * 10000U) / elapsedMs;
        uint32_t hdmiFps10 = (s_win.flushCount * 10000U) / elapsedMs;
        uint32_t rxKbps    = static_cast<uint32_t>((static_cast<uint64_t>(s_win.vncRxBytes) * 1000ULL) / (elapsedMs * 1024ULL));

        uint32_t avgAreaPct = 0;
        if (s_win.vncUpdates > 0 && vncW > 0 && vncH > 0)
        {
            uint64_t fullPixels = static_cast<uint64_t>(vncW) * static_cast<uint64_t>(vncH) * s_win.vncUpdates;
            avgAreaPct = static_cast<uint32_t>((s_win.vncDirtyPixels * 100ULL) / fullPixels);
        }

        xil_printf(
            "[Perf %ums] VNC %ux%u: %u.%u fps (%u fbu, %u rects[jpg=%u z=%u fill=%u], %u%% area, %u KB/s, %u pkts) | "
            "HDMI: %u.%u fps | "
            "cpu=%u%% (rxbuf=%u inflate=%u px=%u copy=%u dcache=%u ms) | "
            "fbu(wait=%u rx=%u ms)\r\n",
            (unsigned)elapsedMs,
            (unsigned)vncW, (unsigned)vncH,
            (unsigned)(vncFps10 / 10U), (unsigned)(vncFps10 % 10U),
            (unsigned)s_win.vncUpdates, (unsigned)s_win.vncRects,
            (unsigned)s_win.rectJpeg, (unsigned)s_win.rectZlib, (unsigned)s_win.rectFill,
            (unsigned)avgAreaPct, (unsigned)rxKbps, (unsigned)s_win.ethPackets,
            (unsigned)(hdmiFps10 / 10U), (unsigned)(hdmiFps10 % 10U),
            (unsigned)cpuPct,
            (unsigned)rxCopyMs, (unsigned)inflateMs, (unsigned)pxMs,
            (unsigned)copyMs, (unsigned)cacheMs,
            (unsigned)fbuWaitMs, (unsigned)fbuRxMs);
    }

    reset();
#else
    (void)vncActive;
    (void)vncW;
    (void)vncH;
#endif
}
