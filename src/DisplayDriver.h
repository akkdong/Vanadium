// DisplayDriver.h
// Hardware display driver (VTC, AXI VDMA dual framebuffer, GPIO, GIC, SCU Timer)
// and LVGL display integration for Zynq-7000 bare-metal.
//

#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "lvgl.h"
#include "xscugic.h"

class DisplayDriver
{
public:
    // Initialize GPIO, VTC, VDMA, GIC, 1ms SCU Timer, and LVGL display.
    // Global CPU IRQ remains disabled until enableInterrupts() is called
    // (after lwIP/xemac_add has registered its Ethernet IRQ handler).
    static bool init();

    // Enable ARM global IRQ exceptions after all peripherals are registered.
    static void enableInterrupts();

    // Accessors
    static lv_display_t*   getDisplay();
    static XScuGic*        getIntc();
    static uint32_t        getTicksMs();
    static uint64_t        getGlobalTimerCount();
    static const uint32_t* getActiveFrameBuffer(uint16_t* outWidth, uint16_t* outHeight);

    // Periodic timer flag consumers driven by the 1ms SCU timer ISR
    // (called safely from the bare-metal main loop, never from ISR context)
    static bool consumeTcpFastTmrFlag();
    static bool consumeTcpSlowTmrFlag();
    static bool consumeSecTmrFlag();
    static bool consumeMinTmrFlag();

    // Direct-to-VDMA VNC presentation API (bypasses LVGL full-frame software copy)
    static void enterDirectVncMode();
    static void exitDirectVncMode();
    static bool isDirectVncMode();
    static void submitDirectVncDirty(const uint32_t* srcFb, uint16_t srcW, uint16_t srcH,
                                     uint16_t dx, uint16_t dy, uint16_t dw, uint16_t dh);
    static void pollDirectVncPresent();

private:
    static bool initGpio();
    static bool initVtc();
    static bool initVdma();
    static bool initGicAndTimer();
    static bool initLvglDisplay();

    static void timerIntrHandler(void* callbackRef);
    static void mm2sCallback(void* callbackRef, uint32_t mask);
    static void mm2sErrorCallback(void* callbackRef, uint32_t mask);
    static void lvglFlushCb(lv_display_t* disp, const lv_area_t* area, uint8_t* pxMap);
};
