// DisplayUI.h
// LVGL user interface manager for Vanadium Network Display.
// Manages two screens:
//   1. Standby Screen - Displays device connection info (IP, port, PIN) and status.
//   2. VNC Screen     - Displays the live remote VNC framebuffer.
//

#pragma once

#include <stdint.h>
#include <stdbool.h>

#include "lvgl.h"

class DisplayUI
{
public:
    enum Mode_e
    {
        MODE_STANDBY = 0,
        MODE_VNC,
    };

public:
    DisplayUI();

    // Build both LVGL screens and activate the Standby screen.
    void init(uint16_t ctrlPort, const char* accessPin);

    // Update Standby screen fields
    void setNetworkInfo(const char* ipStr, bool linkUp, bool dhcpPending);
    void setAccessPin(const char* accessPin);
    void setStatusMessage(const char* msg, bool isError = false);

    // Switch between Standby and VNC screens
    void showStandby(const char* statusMsg = NULL, bool isError = false);
    void showVncScreen(const uint32_t* fb, uint16_t width, uint16_t height);

    // Notify display that VNC framebuffer contents have been updated
    void updateVncFrame(const uint32_t* fb, uint16_t width, uint16_t height,
                        uint16_t dx, uint16_t dy, uint16_t dw, uint16_t dh);

    // Detach VNC framebuffer pointer safely before VncClient frees its buffer
    void clearVncBuffer();

    Mode_e getMode() const           { return m_mode; }
    bool   isDirectVncActive() const { return m_directVnc; }

private:
    void createStandbyScreen();
    void createVncScreen();
    void bindVncImage(const uint32_t* fb, uint16_t width, uint16_t height);

private:
    Mode_e         m_mode;
    bool           m_directVnc;
    uint16_t       m_ctrlPort;

    // Standby screen widgets
    lv_obj_t*      m_standbyScreen;
    lv_obj_t*      m_ipLabel;
    lv_obj_t*      m_pinLabel;
    lv_obj_t*      m_linkDot;
    lv_obj_t*      m_linkLabel;
    lv_obj_t*      m_statusLabel;

    // VNC screen widgets and image descriptor
    lv_obj_t*      m_vncScreen;
    lv_obj_t*      m_vncImage;
    lv_image_dsc_t m_vncImgDsc;
    const uint32_t* m_boundFb;
    uint16_t       m_boundWidth;
    uint16_t       m_boundHeight;
};
