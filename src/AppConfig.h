// AppConfig.h
// Central compile-time configuration for Vanadium Network Display
//

#pragma once

#include <stdint.h>

// ============================================================
// HDMI Display & Framebuffer Configuration
// ============================================================
#define APP_DISP_HOR_RES            1280
#define APP_DISP_VER_RES            720
#define APP_DISP_BYTES_PER_PIXEL    4
#define APP_DISP_FRAME_PIXELS       (APP_DISP_HOR_RES * APP_DISP_VER_RES)
#define APP_DISP_FRAME_BYTES        (APP_DISP_FRAME_PIXELS * APP_DISP_BYTES_PER_PIXEL)

// ============================================================
// Network & lwIP Configuration
// ============================================================

// Locally administered MAC address for Zynq GEM0
#define APP_MAC_ADDR_0              0x00
#define APP_MAC_ADDR_1              0x0A
#define APP_MAC_ADDR_2              0x35
#define APP_MAC_ADDR_3              0x00
#define APP_MAC_ADDR_4              0x01
#define APP_MAC_ADDR_5              0x02

// Static IP fallback (used immediately when LWIP_DHCP == 0, or on DHCP timeout)
#define APP_STATIC_IP_0             192
#define APP_STATIC_IP_1             168
#define APP_STATIC_IP_2             1
#define APP_STATIC_IP_3             10

#define APP_STATIC_NETMASK_0        255
#define APP_STATIC_NETMASK_1        255
#define APP_STATIC_NETMASK_2        255
#define APP_STATIC_NETMASK_3        0

#define APP_STATIC_GW_0             192
#define APP_STATIC_GW_1             168
#define APP_STATIC_GW_2             1
#define APP_STATIC_GW_3             1

// DHCP lease acquisition timeout in milliseconds before falling back to static IP
#define APP_DHCP_TIMEOUT_MS         12000U

// Maximum Ethernet packets processed per main-loop poll iteration
#define APP_ETH_POLL_MAX_PACKETS    256

// ============================================================
// Remote Control TCP Server Configuration
// ============================================================
#define APP_CTRL_SERVER_PORT        5999
#define APP_CTRL_MAX_CLIENTS        4
#define APP_CTRL_LINE_BUF_SIZE      256
#define APP_CTRL_IDLE_TIMEOUT_TICKS 120  // ~60s with 500ms coarse tcp_poll ticks (0 = disabled)

// Default VNC port when omitted in CONNECT command
#define APP_VNC_DEFAULT_PORT        5900

// ============================================================
// Device Access PIN Configuration
// ============================================================
// Define APP_FIXED_ACCESS_PIN (e.g. "123456") to override boot-time random 6-digit PIN
// for automated testing or debugging.
// #define APP_FIXED_ACCESS_PIN     "123456"

#define APP_ACCESS_PIN_LEN          6

// ============================================================
// Performance Profiling Configuration
// ============================================================
// Set to 1 to print periodic 2-second VNC/LVGL/lwIP timing breakdowns over UART.
#define APP_ENABLE_PERF_STATS       1
#define APP_PERF_REPORT_INTERVAL_MS 2000U
