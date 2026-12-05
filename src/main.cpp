// main.cpp
// Entry point and application controller for Vanadium Network Display.
// Integrates HDMI VDMA/VTC display, LVGL UI, lwIP networking, TCP Control Server,
// and bare-metal VncClient.
//

#include <stdio.h>
#include <string.h>

extern "C" {
#include "xil_printf.h"
}

#include "AppConfig.h"
#include "DisplayDriver.h"
#include "DisplayUI.h"
#include "NetworkManager.h"
#include "ControlServer.h"
#include "PinGenerator.h"
#include "VncClient.h"
#include "PerfStats.h"

namespace {

struct AppContext
{
    NetworkManager network;
    ControlServer  ctrlServer;
    DisplayUI      ui;
    VncClient      vnc;

    char           accessPin[16];
    char           targetHost[64];
    uint16_t       targetPort;
    bool           vncConnecting;
    bool           stopRequested;
};

static AppContext g_app;

static const char* vncErrorToString(VncClient::Error_e err)
{
    switch (err)
    {
    case VncClient::ERROR_SOCKET_FAILED:
        return "VNC failed: TCP PCB allocation error";
    case VncClient::ERROR_CONNECT_FAILED:
        return "VNC failed: Unable to connect to server";
    case VncClient::ERROR_HANDSHAKE_FAILED:
        return "VNC failed: Handshake or auth error";
    default:
        return "VNC connection error";
    }
}

// ============================================================
// Network Status Callback
// ============================================================
static void onNetworkStatus(const char* ipStr, bool linkUp, bool dhcpPending, void* userData)
{
    AppContext* app = static_cast<AppContext*>(userData);
    if (!app)
        return;

    app->ui.setNetworkInfo(ipStr, linkUp, dhcpPending);
}

// ============================================================
// VncClient Callbacks
// ============================================================
static void onVncEvent(VncClient* client, VncClient::EventType_e ev,
                       VncClient::Error_e err, void* userData)
{
    AppContext* app = static_cast<AppContext*>(userData);
    if (!app)
        return;

    switch (ev)
    {
    case VncClient::EVENT_CLIENT_STARTED:
        app->vncConnecting = false;
        xil_printf("[App] VNC started: %s:%u (%ux%u)\r\n",
                   app->targetHost, (unsigned)app->targetPort,
                   (unsigned)client->getWidth(), (unsigned)client->getHeight());
        app->ui.showVncScreen(client->getFrameBuffer(),
                              client->getWidth(), client->getHeight());
        break;

    case VncClient::EVENT_CLIENT_FINISHED:
        app->vncConnecting = false;
        if (app->stopRequested)
        {
            app->stopRequested = false;
            xil_printf("[App] VNC stopped by remote command\r\n");
            app->ui.showStandby("Stopped by remote command", false);
        }
        else
        {
            xil_printf("[App] VNC connection closed\r\n");
            app->ui.showStandby("VNC session disconnected", false);
        }
        break;

    case VncClient::EVENT_CLIENT_FAILED:
    {
        app->vncConnecting = false;
        app->stopRequested = false;
        const char* msg = vncErrorToString(err);
        xil_printf("[App] %s\r\n", msg);
        app->ui.showStandby(msg, true);
        break;
    }

    case VncClient::EVENT_CLIENT_UPDATE_FRAME:
    default:
        break;
    }
}

static void onVncFrame(VncClient* client, const uint32_t* fb,
                       uint16_t w, uint16_t h, void* userData)
{
    AppContext* app = static_cast<AppContext*>(userData);
    if (!app)
        return;

    uint16_t dx = 0, dy = 0, dw = w, dh = h;
    if (client)
        client->getDirtyRect(&dx, &dy, &dw, &dh);

    app->ui.updateVncFrame(fb, w, h, dx, dy, dw, dh);
}

// ============================================================
// ControlServer Callbacks
// ============================================================
static bool onCtrlConnect(const char* host, uint16_t port, const char* password,
                          char* errBuf, size_t errBufSize, void* userData)
{
    AppContext* app = static_cast<AppContext*>(userData);
    if (!app || !host || !host[0])
    {
        snprintf(errBuf, errBufSize, "Invalid host");
        return false;
    }

    if (!app->network.isLinkUp())
    {
        snprintf(errBuf, errBufSize, "Ethernet link is down");
        return false;
    }

    // Detach any active VNC framebuffer from LVGL before VncClient resets/frees it
    app->ui.clearVncBuffer();

    strncpy(app->targetHost, host, sizeof(app->targetHost) - 1);
    app->targetHost[sizeof(app->targetHost) - 1] = '\0';
    app->targetPort    = port;
    app->vncConnecting = true;
    app->stopRequested = false;

    char statusMsg[128];
    snprintf(statusMsg, sizeof(statusMsg), "Connecting to %s:%u...", host, (unsigned)port);
    app->ui.showStandby(statusMsg, false);

    xil_printf("[App] Remote request: CONNECT %s:%u\r\n", host, (unsigned)port);

    if (!app->vnc.connectToServer(host, port, password))
    {
        app->vncConnecting = false;
        snprintf(errBuf, errBufSize, "%s", vncErrorToString(app->vnc.getLastError()));
        return false;
    }

    return true;
}

static void onCtrlStop(void* userData)
{
    AppContext* app = static_cast<AppContext*>(userData);
    if (!app)
        return;

    xil_printf("[App] Remote request: STOP\r\n");

    // Detach framebuffer pointer from LVGL before disconnect frees it
    app->ui.clearVncBuffer();
    app->stopRequested = true;
    app->vncConnecting = false;

    VncClient::ClientState_e st = app->vnc.getState();
    if (st != VncClient::STATE_IDLE && st != VncClient::STATE_CLOSED)
    {
        app->vnc.disconnect();
    }

    app->stopRequested = false;
    app->ui.showStandby("Stopped by remote command", false);
}

static void onCtrlStatus(char* outBuf, size_t outBufSize, void* userData)
{
    AppContext* app = static_cast<AppContext*>(userData);
    if (!app || !outBuf || outBufSize == 0)
        return;

    if (app->vnc.isConnected())
    {
        snprintf(outBuf, outBufSize, "STATE=VNC IP=%s TARGET=%s:%u RES=%ux%u",
                 app->network.getIpString(),
                 app->targetHost, (unsigned)app->targetPort,
                 (unsigned)app->vnc.getWidth(), (unsigned)app->vnc.getHeight());
    }
    else if (app->vncConnecting)
    {
        snprintf(outBuf, outBufSize, "STATE=CONNECTING IP=%s TARGET=%s:%u",
                 app->network.getIpString(),
                 app->targetHost, (unsigned)app->targetPort);
    }
    else
    {
        snprintf(outBuf, outBufSize, "STATE=STANDBY IP=%s LINK=%s",
                 app->network.getIpString(),
                 app->network.isLinkUp() ? "UP" : "DOWN");
    }
}

static bool onCtrlFramebuffer(const uint32_t** outFb, uint16_t* outWidth, uint16_t* outHeight,
                              void* userData)
{
    (void)userData;
    const uint32_t* fb = DisplayDriver::getActiveFrameBuffer(outWidth, outHeight);
    if (!fb)
        return false;
    if (outFb)
        *outFb = fb;
    return true;
}

} // anonymous namespace

// ============================================================
// Application Entry Point
// ============================================================
int main()
{
    xil_printf("\r\n========================================\r\n");
    xil_printf(" Vanadium Network Display (Bare-Metal)\r\n");
    xil_printf("========================================\r\n");

    // 1. Initialize HDMI VDMA/VTC, GPIO, LVGL display, GIC, and 1ms SCU timer
    if (!DisplayDriver::init())
    {
        xil_printf("[Main] Fatal: DisplayDriver::init() failed\r\n");
        while (1) {}
    }

    // 2. Initialize lwIP stack and Zynq GEM0 Ethernet (registers EMAC IRQ in GIC)
    if (!g_app.network.init(onNetworkStatus, &g_app))
    {
        xil_printf("[Main] Fatal: NetworkManager::init() failed\r\n");
        while (1) {}
    }

    // 3. Enable ARM global interrupts now that all IRQ handlers are registered
    DisplayDriver::enableInterrupts();

    // 4. Generate 6-digit access PIN for this boot session
    PinGenerator::generate(g_app.accessPin, sizeof(g_app.accessPin),
                           g_app.network.getMacAddress());
    xil_printf("[Main] Device Access PIN: %s\r\n", g_app.accessPin);

    // 5. Initialize LVGL Standby & VNC screens and display initial connection info
    g_app.ui.init(APP_CTRL_SERVER_PORT, g_app.accessPin);
    g_app.ui.setNetworkInfo(g_app.network.getIpString(),
                            g_app.network.isLinkUp(),
                            g_app.network.isDhcpPending());

    // 6. Configure VncClient callbacks
    VncClient::Callbacks vncCb;
    vncCb.onEvent       = onVncEvent;
    vncCb.onFrameUpdate = onVncFrame;
    vncCb.userData      = &g_app;
    g_app.vnc.setCallbacks(&vncCb);

    // 7. Start TCP Control Server
    ControlServer::Callbacks ctrlCb;
    ctrlCb.onConnectRequest     = onCtrlConnect;
    ctrlCb.onStopRequest        = onCtrlStop;
    ctrlCb.onStatusRequest      = onCtrlStatus;
    ctrlCb.onFramebufferRequest = onCtrlFramebuffer;
    ctrlCb.userData             = &g_app;

    if (!g_app.ctrlServer.start(APP_CTRL_SERVER_PORT, g_app.accessPin, &ctrlCb))
    {
        xil_printf("[Main] Fatal: ControlServer::start() failed\r\n");
        g_app.ui.setStatusMessage("Error: Control server failed to start", true);
    }

    xil_printf("[Main] System ready. Control server on %s:%u (PIN: %s)\r\n",
               g_app.network.getIpString(),
               (unsigned)APP_CTRL_SERVER_PORT,
               g_app.accessPin);

    // 8. Bare-metal super-loop
    PerfStats::reset();
    while (1)
    {
        g_app.network.poll();
        g_app.vnc.poll();
        if (g_app.ui.isDirectVncActive())
            DisplayDriver::pollDirectVncPresent();
        else
            lv_timer_handler();
#if APP_ENABLE_PERF_STATS
        PerfStats::maybeReport(g_app.vnc.isConnected(),
                               g_app.vnc.getWidth(),
                               g_app.vnc.getHeight());
#endif
    }

    return 0;
}
