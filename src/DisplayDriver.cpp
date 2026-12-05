// DisplayDriver.cpp
// Hardware display driver (VTC, AXI VDMA dual framebuffer, GPIO, GIC, SCU Timer)
// and LVGL display integration for Zynq-7000 bare-metal.
//

#include "DisplayDriver.h"
#include "AppConfig.h"
#include "PerfStats.h"

#include <string.h>

extern "C" {
#include "xparameters.h"
#include "xil_cache.h"
#include "xil_io.h"
#include "xil_printf.h"
#include "xil_exception.h"
#include "xaxivdma.h"
#include "xvtc.h"
#include "xgpio.h"
#include "xscutimer.h"
#include "xscugic.h"
#include "xiltimer.h"
}

// ============================================================
// Hardware Device & Interrupt IDs
// ============================================================
#define DISP_TIMER_DEVICE_ID    XPAR_XSCUTIMER_0_DEVICE_ID
#define DISP_INTC_DEVICE_ID     XPAR_SCUGIC_SINGLE_DEVICE_ID
#define DISP_TIMER_INTR_ID      XPAR_SCUTIMER_INTR
#define DISP_VDMA_MM2S_INTR_ID  XPAR_FABRIC_AXI_VDMA_0_MM2S_INTROUT_INTR

// SCU Timer runs at CPU_CLK / 2; compute reload value for 1 ms tick
#define DISP_TIMER_LOAD_VALUE   ((XPAR_CPU_CORTEXA9_0_CPU_CLK_FREQ_HZ / 2U / 1000U) - 1U)

// Zynq-7000 Cortex-A9 64-bit Global Timer registers (always counts UP at CPU_CLK / 2)
#define GLOBAL_TMR_BASEADDR          XPAR_PS7_GLOBALTIMER_0_S_AXI_BASEADDR
#define GLOBAL_TMR_COUNTER_LOWER_OFF 0x00U
#define GLOBAL_TMR_COUNTER_UPPER_OFF 0x04U
#define GLOBAL_TMR_CONTROL_OFF       0x08U

// ============================================================
// Global Timer Sleep Override (Workaround for xiltimer scutimer bug)
// ============================================================
// Xilinx xiltimer v1.1 scutimer.c treats XScuTimer (a down-counter) as an
// up-counter, causing sleep()/usleep() to return immediately and also
// conflicting with our 1ms XScuTimer tick interrupt. Redirecting TimerInst
// to the 64-bit ARM Global Timer fixes sleep() for lwIP PHY autonegotiation
// and keeps XScuTimer exclusively owned by DisplayDriver.
static void ensureGlobalTimerEnabled()
{
    uint32_t ctrl = Xil_In32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_CONTROL_OFF);
    if ((ctrl & 0x1U) == 0U)
    {
        Xil_Out32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_CONTROL_OFF, 0x0U);
        Xil_Out32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_COUNTER_LOWER_OFF, 0x0U);
        Xil_Out32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_COUNTER_UPPER_OFF, 0x0U);
        Xil_Out32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_CONTROL_OFF, 0x1U);
    }
}

static uint64_t readGlobalTimer64()
{
    uint32_t high = 0;
    uint32_t low  = 0;
    do
    {
        high = Xil_In32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_COUNTER_UPPER_OFF);
        low  = Xil_In32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_COUNTER_LOWER_OFF);
    } while (Xil_In32(GLOBAL_TMR_BASEADDR + GLOBAL_TMR_COUNTER_UPPER_OFF) != high);

    return (static_cast<uint64_t>(high) << 32) | static_cast<uint64_t>(low);
}

static void globalTimerSleepHandler(XTimer* instancePtr, u32 delay, XTimer_DelayType delayType)
{
    (void)instancePtr;
    if (delay == 0U || delayType == 0U)
        return;

    ensureGlobalTimerEnabled();

    const uint64_t countsPerSec = static_cast<uint64_t>(XPAR_CPU_CORTEXA9_0_CPU_CLK_FREQ_HZ) / 2ULL;
    const uint64_t waitTicks    = (static_cast<uint64_t>(delay) * countsPerSec) / static_cast<uint64_t>(delayType);
    const uint64_t startTicks   = readGlobalTimer64();

    while ((readGlobalTimer64() - startTicks) < waitTicks)
    {
        // Busy-wait on the 64-bit hardware Global Timer
    }
}

static void installGlobalTimerSleep()
{
    ensureGlobalTimerEnabled();
    TimerInst.XTimer_ModifyInterval = globalTimerSleepHandler;
    TimerInst.XSleepTimer_Stop      = NULL;
}

// ============================================================
// Static Driver State & 64-Byte Aligned Dual Framebuffers
// ============================================================
static uint32_t s_frame0[APP_DISP_FRAME_PIXELS] __attribute__((aligned(64)));
static uint32_t s_frame1[APP_DISP_FRAME_PIXELS] __attribute__((aligned(64)));

static XGpio         s_gpio;
static XVtc          s_vtc;
static XAxiVdma      s_vdma;
static XScuTimer     s_timer;
static XScuGic       s_intc;
static lv_display_t* s_lvDisp = NULL;

static volatile int           s_vdmaFlushPending  = 0;
static lv_display_t* volatile s_pendingDisp       = NULL;
static volatile uint32_t      s_msTicks           = 0;
static volatile uint8_t       s_tcpFastTmrFlag    = 0;
static volatile uint8_t       s_tcpSlowTmrFlag    = 0;
static volatile uint8_t       s_secTmrFlag        = 0;
static volatile uint8_t       s_minTmrFlag        = 0;

// Direct-to-VDMA VNC presentation state (lock-free double-buffered dirty rect tracking)
struct DirtyRect
{
    bool     valid;
    uint16_t x1;
    uint16_t y1;
    uint16_t x2;
    uint16_t y2;
};

static volatile bool   s_directMode        = false;
static volatile int    s_directSwapPending = 0;
static int             s_frontBufIdx       = 0;
static DirtyRect       s_bufDirty[2]       = { {false, 0, 0, 0, 0}, {false, 0, 0, 0, 0} };
static bool            s_directHasNewFrame = false;
static const uint32_t* s_directSrcFb       = NULL;
static uint16_t        s_directSrcW        = 0;
static uint16_t        s_directSrcH        = 0;

static void expandDirtyRect(DirtyRect& dst, uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    if (!dst.valid)
    {
        dst.valid = true;
        dst.x1    = x1;
        dst.y1    = y1;
        dst.x2    = x2;
        dst.y2    = y2;
    }
    else
    {
        if (x1 < dst.x1) dst.x1 = x1;
        if (y1 < dst.y1) dst.y1 = y1;
        if (x2 > dst.x2) dst.x2 = x2;
        if (y2 > dst.y2) dst.y2 = y2;
    }
}

// ============================================================
// Public API
// ============================================================
bool DisplayDriver::init()
{
    // Redirect xiltimer sleep()/usleep() to the 64-bit Global Timer before any
    // peripheral or lwIP PHY driver invokes sleep().
    installGlobalTimerSleep();

    xil_printf("[Display] Initializing HDMI display (%dx%d, 32-bit dual FB)...\r\n",
               APP_DISP_HOR_RES, APP_DISP_VER_RES);

    if (!initGpio())
    {
        xil_printf("[Display] GPIO initialization failed\r\n");
        return false;
    }

    // Clear both framebuffers to black and flush to DDR before starting VDMA
    memset(s_frame0, 0, sizeof(s_frame0));
    memset(s_frame1, 0, sizeof(s_frame1));
    Xil_DCacheFlushRange((INTPTR)s_frame0, sizeof(s_frame0));
    Xil_DCacheFlushRange((INTPTR)s_frame1, sizeof(s_frame1));

    if (!initVtc())
    {
        xil_printf("[Display] VTC initialization failed\r\n");
        return false;
    }

    if (!initVdma())
    {
        xil_printf("[Display] VDMA initialization failed\r\n");
        return false;
    }

    if (!initLvglDisplay())
    {
        xil_printf("[Display] LVGL display initialization failed\r\n");
        return false;
    }

    if (!initGicAndTimer())
    {
        xil_printf("[Display] GIC/Timer initialization failed\r\n");
        return false;
    }

    xil_printf("[Display] Initialization complete\r\n");
    return true;
}

void DisplayDriver::enableInterrupts()
{
    Xil_ExceptionEnable();
}

lv_display_t* DisplayDriver::getDisplay()
{
    return s_lvDisp;
}

XScuGic* DisplayDriver::getIntc()
{
    return &s_intc;
}

uint32_t DisplayDriver::getTicksMs()
{
    return s_msTicks;
}

uint64_t DisplayDriver::getGlobalTimerCount()
{
    ensureGlobalTimerEnabled();
    return readGlobalTimer64();
}

const uint32_t* DisplayDriver::getActiveFrameBuffer(uint16_t* outWidth, uint16_t* outHeight)
{
    if (outWidth)  *outWidth  = APP_DISP_HOR_RES;
    if (outHeight) *outHeight = APP_DISP_VER_RES;
    return (s_frontBufIdx == 0) ? s_frame0 : s_frame1;
}

bool DisplayDriver::consumeTcpFastTmrFlag()
{
    if (s_tcpFastTmrFlag)
    {
        s_tcpFastTmrFlag = 0;
        return true;
    }
    return false;
}

bool DisplayDriver::consumeTcpSlowTmrFlag()
{
    if (s_tcpSlowTmrFlag)
    {
        s_tcpSlowTmrFlag = 0;
        return true;
    }
    return false;
}

bool DisplayDriver::consumeSecTmrFlag()
{
    if (s_secTmrFlag)
    {
        s_secTmrFlag = 0;
        return true;
    }
    return false;
}

bool DisplayDriver::consumeMinTmrFlag()
{
    if (s_minTmrFlag)
    {
        s_minTmrFlag = 0;
        return true;
    }
    return false;
}

// ============================================================
// Direct-to-VDMA VNC Presentation (Bypasses LVGL Software Copy)
// ============================================================
void DisplayDriver::enterDirectVncMode()
{
    // Release any pending LVGL flush before switching ownership of frame0/frame1
    if (s_vdmaFlushPending && s_pendingDisp != NULL)
    {
        lv_display_t* disp = s_pendingDisp;
        s_vdmaFlushPending = 0;
        s_pendingDisp      = NULL;
        lv_display_flush_ready(disp);
    }

    s_directMode        = true;
    s_directSwapPending = 0;
    s_directHasNewFrame = false;
    s_directSrcFb       = NULL;
    s_directSrcW        = 0;
    s_directSrcH        = 0;
    s_bufDirty[0].valid = false;
    s_bufDirty[1].valid = false;

    // Clear both framebuffers to black for clean letterboxing if remote < 720p
    memset(s_frame0, 0, sizeof(s_frame0));
    memset(s_frame1, 0, sizeof(s_frame1));
    Xil_DCacheFlushRange((INTPTR)s_frame0, sizeof(s_frame0));
    Xil_DCacheFlushRange((INTPTR)s_frame1, sizeof(s_frame1));

    s_frontBufIdx = 0;
    XAxiVdma_StartParking(&s_vdma, 0, XAXIVDMA_READ);
}

void DisplayDriver::exitDirectVncMode()
{
    if (!s_directMode)
        return;

    s_directMode        = false;
    s_directSwapPending = 0;
    s_directHasNewFrame = false;
    s_directSrcFb       = NULL;
    s_directSrcW        = 0;
    s_directSrcH        = 0;
    s_bufDirty[0].valid = false;
    s_bufDirty[1].valid = false;
}

bool DisplayDriver::isDirectVncMode()
{
    return s_directMode;
}

void DisplayDriver::submitDirectVncDirty(const uint32_t* srcFb, uint16_t srcW, uint16_t srcH,
                                         uint16_t dx, uint16_t dy, uint16_t dw, uint16_t dh)
{
    if (!s_directMode || !srcFb || srcW == 0 || srcH == 0 || dw == 0 || dh == 0)
        return;

    if (dx >= srcW || dy >= srcH)
        return;

    uint16_t x2 = static_cast<uint16_t>(dx + dw - 1U);
    uint16_t y2 = static_cast<uint16_t>(dy + dh - 1U);
    if (x2 >= srcW) x2 = static_cast<uint16_t>(srcW - 1U);
    if (y2 >= srcH) y2 = static_cast<uint16_t>(srcH - 1U);

    // Record dirty region for both framebuffers so back buffer always stays coherent
    expandDirtyRect(s_bufDirty[0], dx, dy, x2, y2);
    expandDirtyRect(s_bufDirty[1], dx, dy, x2, y2);

    s_directSrcFb       = srcFb;
    s_directSrcW        = srcW;
    s_directSrcH        = srcH;
    s_directHasNewFrame = true;

    // Present immediately if VDMA is not waiting on a prior VSync swap
    pollDirectVncPresent();
}

void DisplayDriver::pollDirectVncPresent()
{
    if (!s_directMode || !s_directHasNewFrame || !s_directSrcFb || s_directSwapPending)
        return;

    const int backIdx = 1 - s_frontBufIdx;
    DirtyRect& dr     = s_bufDirty[backIdx];
    if (!dr.valid)
    {
        s_directHasNewFrame = false;
        return;
    }

    uint32_t* dstFb = (backIdx == 0) ? s_frame0 : s_frame1;
    const uint16_t srcW = s_directSrcW;
    const uint16_t srcH = s_directSrcH;
    const uint16_t offX = (srcW < APP_DISP_HOR_RES) ? static_cast<uint16_t>((APP_DISP_HOR_RES - srcW) / 2U) : 0U;
    const uint16_t offY = (srcH < APP_DISP_VER_RES) ? static_cast<uint16_t>((APP_DISP_VER_RES - srcH) / 2U) : 0U;

    const uint16_t x1 = dr.x1;
    const uint16_t y1 = dr.y1;
    const uint16_t x2 = (dr.x2 < srcW) ? dr.x2 : static_cast<uint16_t>(srcW - 1U);
    const uint16_t y2 = (dr.y2 < srcH) ? dr.y2 : static_cast<uint16_t>(srcH - 1U);
    const uint16_t copyW = static_cast<uint16_t>(x2 - x1 + 1U);
    const uint16_t copyH = static_cast<uint16_t>(y2 - y1 + 1U);

#if APP_ENABLE_PERF_STATS
    uint64_t t0 = PerfStats::nowTicks();
#endif

    if (srcW == APP_DISP_HOR_RES && offX == 0 && x1 == 0 && copyW == APP_DISP_HOR_RES)
    {
        // Fast path: contiguous full-width scanlines in a single memcpy
        const size_t startPix = static_cast<size_t>(y1) * APP_DISP_HOR_RES;
        const size_t bytes    = static_cast<size_t>(copyH) * APP_DISP_HOR_RES * sizeof(uint32_t);
        memcpy(dstFb + startPix, s_directSrcFb + startPix, bytes);
    }
    else
    {
        // Partial-width or centered copy row-by-row
        const size_t rowBytes = static_cast<size_t>(copyW) * sizeof(uint32_t);
        for (uint16_t row = 0; row < copyH; ++row)
        {
            const uint32_t* srcRow = s_directSrcFb + static_cast<size_t>(y1 + row) * srcW + x1;
            uint32_t*       dstRow = dstFb + static_cast<size_t>(offY + y1 + row) * APP_DISP_HOR_RES + (offX + x1);
            memcpy(dstRow, srcRow, rowBytes);
        }
    }

#if APP_ENABLE_PERF_STATS
    uint64_t t1 = PerfStats::nowTicks();
    PerfStats::addPresentCopyTicks(t1 - t0);
#endif

    // Flush only the modified Y scanline band from D-Cache to DDR
    const size_t flushOffBytes = static_cast<size_t>(offY + y1) * APP_DISP_HOR_RES * sizeof(uint32_t);
    const size_t flushLenBytes = static_cast<size_t>(copyH) * APP_DISP_HOR_RES * sizeof(uint32_t);
    Xil_DCacheFlushRange(reinterpret_cast<INTPTR>(dstFb) + static_cast<INTPTR>(flushOffBytes), flushLenBytes);

#if APP_ENABLE_PERF_STATS
    PerfStats::addFlushCacheTicks(PerfStats::nowTicks() - t1);
    PerfStats::incFlushCount();
#endif

    // Schedule VDMA frame flip on next VSync without blocking the CPU
    dr.valid            = false;
    s_directHasNewFrame = false;
    s_frontBufIdx       = backIdx;
    s_directSwapPending = 1;
    XAxiVdma_StartParking(&s_vdma, backIdx, XAXIVDMA_READ);
}

// ============================================================
// Hardware Initialization Helpers
// ============================================================
bool DisplayDriver::initGpio()
{
    int status = XGpio_Initialize(&s_gpio, XPAR_GPIO_0_DEVICE_ID);
    if (status != XST_SUCCESS)
        return false;

    // Enable output on GPIO channel 2 (HDMI/board status control)
    XGpio_SetDataDirection(&s_gpio, 2, 0);
    XGpio_DiscreteWrite(&s_gpio, 2, 1);
    return true;
}

bool DisplayDriver::initVtc()
{
    XVtc_Config* cfg = XVtc_LookupConfig(XPAR_VTC_0_DEVICE_ID);
    if (!cfg)
        return false;

    if (XVtc_CfgInitialize(&s_vtc, cfg, cfg->BaseAddress) != XST_SUCCESS)
        return false;

    // Vivado VTC IP is preconfigured for 720p timing preset
    XVtc_EnableGenerator(&s_vtc);
    return true;
}

bool DisplayDriver::initVdma()
{
    XAxiVdma_Config* cfg = XAxiVdma_LookupConfig(XPAR_AXIVDMA_0_DEVICE_ID);
    if (!cfg)
    {
        xil_printf("[Display] No AXI VDMA found for ID %d\r\n", XPAR_AXIVDMA_0_DEVICE_ID);
        return false;
    }

    int status = XAxiVdma_CfgInitialize(&s_vdma, cfg, cfg->BaseAddress);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] VDMA CfgInitialize failed: 0x%X\r\n", status);
        return false;
    }

    XAxiVdma_DmaSetup readCfg;
    memset(&readCfg, 0, sizeof(readCfg));
    readCfg.VertSizeInput          = APP_DISP_VER_RES;
    readCfg.HoriSizeInput          = APP_DISP_HOR_RES * APP_DISP_BYTES_PER_PIXEL;
    readCfg.Stride                 = APP_DISP_HOR_RES * APP_DISP_BYTES_PER_PIXEL;
    readCfg.FrameDelay             = 0;
    readCfg.EnableCircularBuf      = 0;
    readCfg.EnableSync             = 0;
    readCfg.PointNum               = 0;
    readCfg.EnableFrameCounter     = 0;
    readCfg.FixedFrameStoreAddr    = 0;
    readCfg.FrameStoreStartAddr[0] = (UINTPTR)s_frame0;
    readCfg.FrameStoreStartAddr[1] = (UINTPTR)s_frame1;

    status = XAxiVdma_DmaConfig(&s_vdma, XAXIVDMA_READ, &readCfg);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] VDMA Read channel config failed: 0x%X\r\n", status);
        return false;
    }

    status = XAxiVdma_DmaSetBufferAddr(&s_vdma, XAXIVDMA_READ, readCfg.FrameStoreStartAddr);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] VDMA Read channel set buffer addr failed: 0x%X\r\n", status);
        return false;
    }

    status = XAxiVdma_DmaStart(&s_vdma, XAXIVDMA_READ);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] VDMA DmaStart failed: 0x%X\r\n", status);
        return false;
    }

    // Start parked on frame 0 until LVGL flushes the first rendered frame
    XAxiVdma_StartParking(&s_vdma, 0, XAXIVDMA_READ);
    return true;
}

bool DisplayDriver::initLvglDisplay()
{
    lv_init();

    s_lvDisp = lv_display_create(APP_DISP_HOR_RES, APP_DISP_VER_RES);
    if (!s_lvDisp)
        return false;

    lv_display_set_color_format(s_lvDisp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_flush_cb(s_lvDisp, lvglFlushCb);
    lv_display_set_buffers(s_lvDisp, s_frame0, s_frame1, sizeof(s_frame0),
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    return true;
}

bool DisplayDriver::initGicAndTimer()
{
    int status;

    // Initialize SCU Timer
    XScuTimer_Config* timerCfg = XScuTimer_LookupConfig(DISP_TIMER_DEVICE_ID);
    if (!timerCfg)
    {
        xil_printf("[Display] XScuTimer_LookupConfig failed\r\n");
        return false;
    }

    status = XScuTimer_CfgInitialize(&s_timer, timerCfg, timerCfg->BaseAddr);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] XScuTimer_CfgInitialize failed: %d\r\n", status);
        return false;
    }

    // Initialize GIC before lwIP xemac_add registers its EMAC handler into XScuGic_ConfigTable
    XScuGic_Config* intcCfg = XScuGic_LookupConfig(DISP_INTC_DEVICE_ID);
    if (!intcCfg)
    {
        xil_printf("[Display] XScuGic_LookupConfig failed\r\n");
        return false;
    }

    status = XScuGic_CfgInitialize(&s_intc, intcCfg, intcCfg->CpuBaseAddress);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] XScuGic_CfgInitialize failed: %d\r\n", status);
        return false;
    }

    // Register GIC master handler in ARM exception table
    Xil_ExceptionInit();
    Xil_ExceptionRegisterHandler(XIL_EXCEPTION_ID_IRQ_INT,
                                 (Xil_ExceptionHandler)XScuGic_InterruptHandler,
                                 &s_intc);

    // Connect VDMA MM2S interrupt handler
    status = XScuGic_Connect(&s_intc, DISP_VDMA_MM2S_INTR_ID,
                             (Xil_InterruptHandler)XAxiVdma_ReadIntrHandler,
                             &s_vdma);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] XScuGic_Connect(VDMA) failed: %d\r\n", status);
        return false;
    }

    // Connect 1ms SCU Timer interrupt handler
    status = XScuGic_Connect(&s_intc, DISP_TIMER_INTR_ID,
                             (Xil_ExceptionHandler)timerIntrHandler,
                             &s_timer);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] XScuGic_Connect(Timer) failed: %d\r\n", status);
        return false;
    }

    // Configure VDMA to trigger an interrupt on every completed frame (VSync).
    // Note: XAxiVdma_SetFrameCounter validates WriteFrameCount != 0 even when S2MM is unused.
    XAxiVdma_FrameCounter frameCfg;
    memset(&frameCfg, 0, sizeof(frameCfg));
    frameCfg.ReadFrameCount       = 1;
    frameCfg.ReadDelayTimerCount  = 0;
    frameCfg.WriteFrameCount      = 1;
    frameCfg.WriteDelayTimerCount = 0;
    status = XAxiVdma_SetFrameCounter(&s_vdma, &frameCfg);
    if (status != XST_SUCCESS)
    {
        xil_printf("[Display] XAxiVdma_SetFrameCounter failed: %d\r\n", status);
        return false;
    }

    // Register VDMA general and error callbacks before enabling interrupts
    XAxiVdma_SetCallBack(&s_vdma, XAXIVDMA_HANDLER_GENERAL,
                         (void*)mm2sCallback, (void*)&s_vdma, XAXIVDMA_READ);
    XAxiVdma_SetCallBack(&s_vdma, XAXIVDMA_HANDLER_ERROR,
                         (void*)mm2sErrorCallback, (void*)&s_vdma, XAXIVDMA_READ);

    // Enable VDMA and Timer interrupts in GIC
    XScuGic_Enable(&s_intc, DISP_VDMA_MM2S_INTR_ID);
    XScuGic_Enable(&s_intc, DISP_TIMER_INTR_ID);

    // Enable VDMA internal MM2S interrupts
    XAxiVdma_IntrEnable(&s_vdma, XAXIVDMA_IXR_ALL_MASK, XAXIVDMA_READ);

    // Configure and start 1ms auto-reload SCU Timer
    XScuTimer_EnableInterrupt(&s_timer);
    XScuTimer_EnableAutoReload(&s_timer);
    XScuTimer_LoadTimer(&s_timer, DISP_TIMER_LOAD_VALUE);
    XScuTimer_Start(&s_timer);

    return true;
}

// ============================================================
// Interrupt Service Routines & LVGL Flush Callback
// ============================================================
void DisplayDriver::timerIntrHandler(void* callbackRef)
{
    XScuTimer* timerPtr = static_cast<XScuTimer*>(callbackRef);

    if (XScuTimer_IsExpired(timerPtr))
    {
        XScuTimer_ClearInterruptStatus(timerPtr);

        // Increment LVGL 1ms tick
        lv_tick_inc(1);

        // Update monotonic millisecond clock and set periodic lwIP timer flags
        uint32_t ticks = s_msTicks + 1U;
        s_msTicks = ticks;

        if ((ticks % 250U) == 0U)
            s_tcpFastTmrFlag = 1;
        if ((ticks % 500U) == 0U)
            s_tcpSlowTmrFlag = 1;
        if ((ticks % 1000U) == 0U)
            s_secTmrFlag = 1;
        if ((ticks % 60000U) == 0U)
            s_minTmrFlag = 1;
    }
}

void DisplayDriver::mm2sCallback(void* callbackRef, uint32_t mask)
{
    (void)callbackRef;

    if (mask & XAXIVDMA_IXR_FRMCNT_MASK)
    {
        if (s_directSwapPending)
            s_directSwapPending = 0;

        if (s_vdmaFlushPending && s_pendingDisp != NULL)
        {
            lv_display_t* disp = s_pendingDisp;
            s_vdmaFlushPending = 0;
            s_pendingDisp      = NULL;
            lv_display_flush_ready(disp);
        }
    }
}

void DisplayDriver::mm2sErrorCallback(void* callbackRef, uint32_t mask)
{
    (void)callbackRef;

    if (mask & XAXIVDMA_IXR_ERROR_MASK)
    {
        xil_printf("[Display] VDMA MM2S Error! Mask: 0x%08X\r\n", (unsigned)mask);
        if (s_directSwapPending)
            s_directSwapPending = 0;

        if (s_vdmaFlushPending && s_pendingDisp != NULL)
        {
            lv_display_t* disp = s_pendingDisp;
            s_vdmaFlushPending = 0;
            s_pendingDisp      = NULL;
            lv_display_flush_ready(disp);
        }
    }
}

void DisplayDriver::lvglFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* pxMap)
{
    (void)area;

    if (lv_display_flush_is_last(disp))
    {
        // Flush CPU D-Cache to DDR so VDMA reads coherent frame pixels
#if APP_ENABLE_PERF_STATS
        uint64_t t0 = PerfStats::nowTicks();
        Xil_DCacheFlushRange((INTPTR)pxMap, APP_DISP_FRAME_BYTES);
        PerfStats::addFlushCacheTicks(PerfStats::nowTicks() - t0);
        PerfStats::incFlushCount();
#else
        Xil_DCacheFlushRange((INTPTR)pxMap, APP_DISP_FRAME_BYTES);
#endif

        // Park VDMA on the newly rendered framebuffer for the next VSync
        int frameIdx = (pxMap == reinterpret_cast<uint8_t*>(s_frame0)) ? 0 : 1;
        s_frontBufIdx = frameIdx;
        s_pendingDisp = disp;
        XAxiVdma_StartParking(&s_vdma, frameIdx, XAXIVDMA_READ);
        s_vdmaFlushPending = 1;
    }
    else
    {
        lv_display_flush_ready(disp);
    }
}
