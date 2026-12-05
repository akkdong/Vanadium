// ControlServer.h
// Bare-metal lwIP Raw API TCP text command server for remote VNC control.
//
// Line-based protocol (CR/LF or LF terminated, case-insensitive command verbs):
//   AUTH <pin>                       - Authenticate session with device access PIN
//   CONNECT <host> [port] [password] - Connect VncClient to remote VNC server
//   STOP / DISCONNECT                - Stop active VNC client and return to standby
//   STATUS                           - Query current display/VNC state
//   FRAMEBUFFER / CAPTURE            - Stream active XRGB8888 HDMI framebuffer
//   PING                             - Liveness check (responds "OK PONG")
//   HELP                             - List supported commands
//   QUIT / EXIT                      - Close control TCP session
//

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "lwip/tcp.h"
#include "lwip/err.h"
#include "lwip/pbuf.h"
#include "AppConfig.h"

class ControlServer
{
public:
    struct Callbacks
    {
        // Return true on accepted connect request; fill errBuf on failure.
        bool (*onConnectRequest)(const char* host, uint16_t port, const char* password,
                                 char* errBuf, size_t errBufSize, void* userData);
        // Stop any active or pending VNC connection.
        void (*onStopRequest)(void* userData);
        // Write a concise single-line status summary into outBuf.
        void (*onStatusRequest)(char* outBuf, size_t outBufSize, void* userData);
        // Provide the active HDMI XRGB8888 framebuffer pointer and dimensions.
        bool (*onFramebufferRequest)(const uint32_t** outFb, uint16_t* outWidth, uint16_t* outHeight,
                                     void* userData);
        void* userData;
    };

public:
    ControlServer();
    ~ControlServer();

    // Start listening on the given TCP port with the given access PIN.
    bool start(uint16_t port, const char* accessPin, const Callbacks* callbacks);
    void stop();

    uint16_t    getPort() const      { return m_port; }
    const char* getAccessPin() const { return m_accessPin; }

private:
    struct Session
    {
        ControlServer*  server;
        struct tcp_pcb* pcb;
        bool            inUse;
        bool            authenticated;
        uint32_t        idleTicks;
        char            lineBuf[APP_CTRL_LINE_BUF_SIZE];
        size_t          lineLen;
        bool            lineOverflow;
        uint8_t*        binOwnedBuf;
        const uint8_t*  binPtr;
        size_t          binRemaining;
    };

private:
    static err_t acceptCallback(void* arg, struct tcp_pcb* newpcb, err_t err);
    static err_t recvCallback(void* arg, struct tcp_pcb* tpcb, struct pbuf* p, err_t err);
    static err_t sentCallback(void* arg, struct tcp_pcb* tpcb, u16_t len);
    static err_t pollCallback(void* arg, struct tcp_pcb* tpcb);
    static void  errCallback(void* arg, err_t err);

    err_t onAccept(struct tcp_pcb* newpcb, err_t err);
    err_t onRecv(Session* sess, struct tcp_pcb* tpcb, struct pbuf* p, err_t err);
    err_t onSent(Session* sess, struct tcp_pcb* tpcb, u16_t len);
    err_t onPoll(Session* sess, struct tcp_pcb* tpcb);
    void  onErr(Session* sess, err_t err);

    Session* allocSession();
    bool     closeSession(Session* sess, bool abortPcb);
    void     sendResponse(Session* sess, const char* msg);
    void     pumpBinaryTx(Session* sess);
    void     releaseBinaryTx(Session* sess);
    bool     processLine(Session* sess, char* line);
    bool     verifyPin(const char* candidate) const;

private:
    struct tcp_pcb* m_listenPcb;
    uint16_t        m_port;
    char            m_accessPin[16];
    Callbacks       m_cb;
    Session         m_sessions[APP_CTRL_MAX_CLIENTS];
};
