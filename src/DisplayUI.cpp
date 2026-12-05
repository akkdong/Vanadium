// DisplayUI.cpp
// LVGL user interface manager for Vanadium Network Display.
//

#include "DisplayUI.h"
#include "DisplayDriver.h"
#include "AppConfig.h"

#include <stdio.h>
#include <string.h>

DisplayUI::DisplayUI()
    : m_mode(MODE_STANDBY)
    , m_directVnc(false)
    , m_ctrlPort(APP_CTRL_SERVER_PORT)
    , m_standbyScreen(NULL)
    , m_ipLabel(NULL)
    , m_pinLabel(NULL)
    , m_linkDot(NULL)
    , m_linkLabel(NULL)
    , m_statusLabel(NULL)
    , m_vncScreen(NULL)
    , m_vncImage(NULL)
    , m_boundFb(NULL)
    , m_boundWidth(0)
    , m_boundHeight(0)
{
    memset(&m_vncImgDsc, 0, sizeof(m_vncImgDsc));
}

void DisplayUI::init(uint16_t ctrlPort, const char* accessPin)
{
    m_ctrlPort = ctrlPort;

    createStandbyScreen();
    createVncScreen();

    setAccessPin(accessPin);
    setNetworkInfo("0.0.0.0", false, false);
    setStatusMessage("Waiting for remote connection...", false);

    m_mode = MODE_STANDBY;
    lv_screen_load(m_standbyScreen);
}

void DisplayUI::createStandbyScreen()
{
    m_standbyScreen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(m_standbyScreen, lv_color_hex(0x0F172A), 0);
    lv_obj_set_style_bg_opa(m_standbyScreen, LV_OPA_COVER, 0);
    lv_obj_remove_flag(m_standbyScreen, LV_OBJ_FLAG_SCROLLABLE);

    // Header title
    lv_obj_t* title = lv_label_create(m_standbyScreen);
    lv_label_set_text(title, "VANADIUM NETWORK DISPLAY");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xF8FAFC), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 56);

    // Header subtitle
    lv_obj_t* subtitle = lv_label_create(m_standbyScreen);
    lv_label_set_text(subtitle, "Remote VNC Receiver  |  Standby Mode");
    lv_obj_set_style_text_font(subtitle, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(subtitle, LV_ALIGN_TOP_MID, 0, 108);

    // Centered connection info card
    lv_obj_t* card = lv_obj_create(m_standbyScreen);
    lv_obj_set_size(card, 780, 380);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 10);
    lv_obj_set_style_bg_color(card, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 20, 0);
    lv_obj_set_style_border_width(card, 2, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(0x334155), 0);
    lv_obj_set_style_pad_all(card, 28, 0);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    // Control Server IP caption
    lv_obj_t* ipCaption = lv_label_create(card);
    lv_label_set_text(ipCaption, "CONTROL SERVER (IP : PORT)");
    lv_obj_set_style_text_font(ipCaption, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(ipCaption, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(ipCaption, LV_ALIGN_TOP_MID, 0, 6);

    // Control Server IP value
    m_ipLabel = lv_label_create(card);
    lv_label_set_text(m_ipLabel, "Initializing...");
    lv_obj_set_style_text_font(m_ipLabel, &lv_font_montserrat_36, 0);
    lv_obj_set_style_text_color(m_ipLabel, lv_color_hex(0x38BDF8), 0);
    lv_obj_align(m_ipLabel, LV_ALIGN_TOP_MID, 0, 38);

    // Horizontal divider 1
    lv_obj_t* div1 = lv_obj_create(card);
    lv_obj_set_size(div1, 680, 2);
    lv_obj_set_style_bg_color(div1, lv_color_hex(0x334155), 0);
    lv_obj_set_style_bg_opa(div1, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(div1, 0, 0);
    lv_obj_align(div1, LV_ALIGN_TOP_MID, 0, 108);

    // Access PIN caption
    lv_obj_t* pinCaption = lv_label_create(card);
    lv_label_set_text(pinCaption, "ACCESS PIN");
    lv_obj_set_style_text_font(pinCaption, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(pinCaption, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(pinCaption, LV_ALIGN_TOP_MID, 0, 130);

    // Access PIN value
    m_pinLabel = lv_label_create(card);
    lv_label_set_text(m_pinLabel, "------");
    lv_obj_set_style_text_font(m_pinLabel, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(m_pinLabel, lv_color_hex(0xFBBF24), 0);
    lv_obj_set_style_text_letter_space(m_pinLabel, 6, 0);
    lv_obj_align(m_pinLabel, LV_ALIGN_TOP_MID, 0, 162);

    // Horizontal divider 2
    lv_obj_t* div2 = lv_obj_create(card);
    lv_obj_set_size(div2, 680, 2);
    lv_obj_set_style_bg_color(div2, lv_color_hex(0x334155), 0);
    lv_obj_set_style_bg_opa(div2, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(div2, 0, 0);
    lv_obj_align(div2, LV_ALIGN_TOP_MID, 0, 244);

    // Usage hint
    lv_obj_t* hintLabel = lv_label_create(card);
    lv_label_set_text(hintLabel, "TCP:  AUTH <PIN>   |   CONNECT <HOST> [PORT] [PASS]   |   STOP");
    lv_obj_set_style_text_font(hintLabel, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(hintLabel, lv_color_hex(0xCBD5E1), 0);
    lv_obj_align(hintLabel, LV_ALIGN_BOTTOM_MID, 0, -10);

    // Bottom status bar container
    lv_obj_t* statusBar = lv_obj_create(m_standbyScreen);
    lv_obj_set_size(statusBar, 780, 54);
    lv_obj_align(statusBar, LV_ALIGN_BOTTOM_MID, 0, -48);
    lv_obj_set_style_bg_color(statusBar, lv_color_hex(0x1E293B), 0);
    lv_obj_set_style_bg_opa(statusBar, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(statusBar, 12, 0);
    lv_obj_set_style_border_width(statusBar, 1, 0);
    lv_obj_set_style_border_color(statusBar, lv_color_hex(0x334155), 0);
    lv_obj_set_style_pad_hor(statusBar, 20, 0);
    lv_obj_set_style_pad_ver(statusBar, 0, 0);
    lv_obj_remove_flag(statusBar, LV_OBJ_FLAG_SCROLLABLE);

    // Ethernet link status dot
    m_linkDot = lv_obj_create(statusBar);
    lv_obj_set_size(m_linkDot, 14, 14);
    lv_obj_set_style_radius(m_linkDot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(m_linkDot, 0, 0);
    lv_obj_set_style_bg_color(m_linkDot, lv_color_hex(0xEF4444), 0);
    lv_obj_set_style_bg_opa(m_linkDot, LV_OPA_COVER, 0);
    lv_obj_align(m_linkDot, LV_ALIGN_LEFT_MID, 0, 0);

    // Ethernet link status text
    m_linkLabel = lv_label_create(statusBar);
    lv_label_set_text(m_linkLabel, "Link: DOWN");
    lv_obj_set_style_text_font(m_linkLabel, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(m_linkLabel, lv_color_hex(0x94A3B8), 0);
    lv_obj_align(m_linkLabel, LV_ALIGN_LEFT_MID, 24, 0);

    // Current application status message
    m_statusLabel = lv_label_create(statusBar);
    lv_label_set_text(m_statusLabel, "Waiting for remote connection...");
    lv_obj_set_style_text_font(m_statusLabel, &lv_font_montserrat_18, 0);
    lv_obj_set_style_text_color(m_statusLabel, lv_color_hex(0xE2E8F0), 0);
    lv_obj_align(m_statusLabel, LV_ALIGN_RIGHT_MID, 0, 0);
}

void DisplayUI::createVncScreen()
{
    m_vncScreen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(m_vncScreen, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(m_vncScreen, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_all(m_vncScreen, 0, 0);
    lv_obj_set_style_border_width(m_vncScreen, 0, 0);
    lv_obj_remove_flag(m_vncScreen, LV_OBJ_FLAG_SCROLLABLE);

    m_vncImage = lv_image_create(m_vncScreen);
    lv_obj_set_style_pad_all(m_vncImage, 0, 0);
    lv_obj_set_style_border_width(m_vncImage, 0, 0);
    lv_obj_center(m_vncImage);
}

void DisplayUI::setNetworkInfo(const char* ipStr, bool linkUp, bool dhcpPending)
{
    if (!m_ipLabel || !m_linkDot || !m_linkLabel)
        return;

    char buf[64];
    if (!linkUp)
    {
        snprintf(buf, sizeof(buf), "Ethernet Disconnected");
        lv_obj_set_style_text_color(m_ipLabel, lv_color_hex(0xF87171), 0);
    }
    else if (dhcpPending || !ipStr || strcmp(ipStr, "0.0.0.0") == 0)
    {
        snprintf(buf, sizeof(buf), "Acquiring IP (DHCP)...");
        lv_obj_set_style_text_color(m_ipLabel, lv_color_hex(0xFBBF24), 0);
    }
    else
    {
        snprintf(buf, sizeof(buf), "%s : %u", ipStr, (unsigned)m_ctrlPort);
        lv_obj_set_style_text_color(m_ipLabel, lv_color_hex(0x38BDF8), 0);
    }
    lv_label_set_text(m_ipLabel, buf);

    lv_obj_set_style_bg_color(m_linkDot,
                              linkUp ? lv_color_hex(0x22C55E) : lv_color_hex(0xEF4444), 0);
    lv_label_set_text(m_linkLabel, linkUp ? "Link: UP" : "Link: DOWN");
    lv_obj_set_style_text_color(m_linkLabel,
                                linkUp ? lv_color_hex(0x86EFAC) : lv_color_hex(0xFCA5A5), 0);
}

void DisplayUI::setAccessPin(const char* accessPin)
{
    if (!m_pinLabel || !accessPin)
        return;

    // Group 6-digit PIN as "XXX XXX" for readability on HDMI monitors
    if (strlen(accessPin) == 6)
    {
        char formatted[16];
        snprintf(formatted, sizeof(formatted), "%.3s %.3s", accessPin, accessPin + 3);
        lv_label_set_text(m_pinLabel, formatted);
    }
    else
    {
        lv_label_set_text(m_pinLabel, accessPin);
    }
}

void DisplayUI::setStatusMessage(const char* msg, bool isError)
{
    if (!m_statusLabel || !msg)
        return;

    lv_label_set_text(m_statusLabel, msg);
    lv_obj_set_style_text_color(m_statusLabel,
                                isError ? lv_color_hex(0xF87171) : lv_color_hex(0xE2E8F0), 0);
}

void DisplayUI::clearVncBuffer()
{
    if (m_directVnc)
    {
        DisplayDriver::exitDirectVncMode();
        m_directVnc = false;
    }

    if (m_vncImage)
        lv_image_set_src(m_vncImage, NULL);

    m_boundFb     = NULL;
    m_boundWidth  = 0;
    m_boundHeight = 0;
    memset(&m_vncImgDsc, 0, sizeof(m_vncImgDsc));
}

void DisplayUI::showStandby(const char* statusMsg, bool isError)
{
    bool wasDirect = m_directVnc;
    clearVncBuffer();

    if (statusMsg)
        setStatusMessage(statusMsg, isError);

    if (m_mode != MODE_STANDBY || wasDirect)
    {
        m_mode = MODE_STANDBY;
        lv_screen_load(m_standbyScreen);
        lv_obj_invalidate(m_standbyScreen);
    }
}

void DisplayUI::bindVncImage(const uint32_t* fb, uint16_t width, uint16_t height)
{
    if (!m_vncImage || !fb || width == 0 || height == 0)
        return;

    memset(&m_vncImgDsc, 0, sizeof(m_vncImgDsc));
    m_vncImgDsc.header.magic  = LV_IMAGE_HEADER_MAGIC;
    m_vncImgDsc.header.cf     = LV_COLOR_FORMAT_XRGB8888;
    m_vncImgDsc.header.flags  = 0;
    m_vncImgDsc.header.w      = width;
    m_vncImgDsc.header.h      = height;
    m_vncImgDsc.header.stride = (uint32_t)width * 4U;
    m_vncImgDsc.data_size     = (uint32_t)width * (uint32_t)height * 4U;
    m_vncImgDsc.data          = reinterpret_cast<const uint8_t*>(fb);

    m_boundFb     = fb;
    m_boundWidth  = width;
    m_boundHeight = height;

    lv_image_set_src(m_vncImage, &m_vncImgDsc);

    if (width <= APP_DISP_HOR_RES && height <= APP_DISP_VER_RES)
    {
        // Render 1:1 centered without resampling overhead
        lv_obj_set_size(m_vncImage, width, height);
        lv_image_set_inner_align(m_vncImage, LV_IMAGE_ALIGN_CENTER);
    }
    else
    {
        // Scale down larger remote desktops to fit within 720p while keeping aspect ratio
        lv_obj_set_size(m_vncImage, APP_DISP_HOR_RES, APP_DISP_VER_RES);
        lv_image_set_inner_align(m_vncImage, LV_IMAGE_ALIGN_CONTAIN);
    }
    lv_obj_center(m_vncImage);
}

void DisplayUI::showVncScreen(const uint32_t* fb, uint16_t width, uint16_t height)
{
    if (width > 0 && height > 0 && width <= APP_DISP_HOR_RES && height <= APP_DISP_VER_RES)
    {
        // Fast path: present directly to dual VDMA framebuffers without LVGL full-frame copy
        if (!m_directVnc)
        {
            DisplayDriver::enterDirectVncMode();
            m_directVnc = true;
        }
        m_mode = MODE_VNC;
        return;
    }

    // Fallback for remote desktops larger than 1280x720: use LVGL aspect-fit scaling
    if (m_directVnc)
    {
        DisplayDriver::exitDirectVncMode();
        m_directVnc = false;
    }

    bindVncImage(fb, width, height);

    if (m_mode != MODE_VNC)
    {
        m_mode = MODE_VNC;
        lv_screen_load(m_vncScreen);
    }
    else if (m_vncImage)
    {
        lv_obj_invalidate(m_vncImage);
    }
}

void DisplayUI::updateVncFrame(const uint32_t* fb, uint16_t width, uint16_t height,
                               uint16_t dx, uint16_t dy, uint16_t dw, uint16_t dh)
{
    if (!fb || width == 0 || height == 0)
        return;

    if (m_mode != MODE_VNC)
    {
        showVncScreen(fb, width, height);
    }

    if (m_directVnc)
    {
        DisplayDriver::submitDirectVncDirty(fb, width, height, dx, dy, dw, dh);
        return;
    }

    if (fb != m_boundFb || width != m_boundWidth || height != m_boundHeight)
    {
        bindVncImage(fb, width, height);
    }
    else if (m_vncImage)
    {
        lv_obj_invalidate(m_vncImage);
    }
}
