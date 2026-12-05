// ControlServer.cpp
// Bare-metal lwIP Raw API TCP text command server for remote VNC control.
//

#include "ControlServer.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

extern "C" {
#include "xil_printf.h"
}

// ============================================================
// Helper Utilities
// ============================================================
static bool strEqualsIgnoreCase(const char* a, const char* b)
{
    while (*a && *b)
    {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        ++a;
        ++b;
    }
    return (*a == '\0' && *b == '\0');
}

static char* skipSpaces(char* p)
{
    while (*p == ' ' || *p == '\t')
        ++p;
    return p;
}

static void rtrimLine(char* s)
{
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == '\r' || s[len - 1] == '\n' ||
                       s[len - 1] == ' '  || s[len - 1] == '\t'))
    {
        s[--len] = '\0';
    }
}

// Extract the next whitespace-delimited token; advances *cursor past the token.
static char* nextToken(char** cursor)
{
    char* p = skipSpaces(*cursor);
    if (*p == '\0')
    {
        *cursor = p;
        return NULL;
    }

    char* start = p;
    while (*p != '\0' && *p != ' ' && *p != '\t')
        ++p;

    if (*p != '\0')
    {
        *p = '\0';
        ++p;
    }

    *cursor = p;
    return start;
}

// ============================================================
// Constructor / Destructor / Lifecycle
// ============================================================
ControlServer::ControlServer()
    : m_listenPcb(NULL)
    , m_port(APP_CTRL_SERVER_PORT)
{
    memset(m_accessPin, 0, sizeof(m_accessPin));
    memset(&m_cb, 0, sizeof(m_cb));
    memset(m_sessions, 0, sizeof(m_sessions));
}

ControlServer::~ControlServer()
{
    stop();
}

bool ControlServer::start(uint16_t port, const char* accessPin, const Callbacks* callbacks)
{
    stop();

    m_port = port;
    if (accessPin)
    {
        strncpy(m_accessPin, accessPin, sizeof(m_accessPin) - 1);
        m_accessPin[sizeof(m_accessPin) - 1] = '\0';
    }
    else
    {
        m_accessPin[0] = '\0';
    }

    if (callbacks)
        m_cb = *callbacks;
    else
        memset(&m_cb, 0, sizeof(m_cb));

    struct tcp_pcb* pcb = tcp_new();
    if (!pcb)
    {
        xil_printf("[CtrlSrv] tcp_new() failed\r\n");
        return false;
    }

    err_t err = tcp_bind(pcb, IP_ADDR_ANY, m_port);
    if (err != ERR_OK)
    {
        xil_printf("[CtrlSrv] tcp_bind(port=%u) failed: %d\r\n", (unsigned)m_port, (int)err);
        tcp_close(pcb);
        return false;
    }

    struct tcp_pcb* listenPcb = tcp_listen_with_backlog(pcb, APP_CTRL_MAX_CLIENTS);
    if (!listenPcb)
    {
        xil_printf("[CtrlSrv] tcp_listen() failed\r\n");
        tcp_close(pcb);
        return false;
    }

    m_listenPcb = listenPcb;
    tcp_arg(m_listenPcb, this);
    tcp_accept(m_listenPcb, acceptCallback);

    xil_printf("[CtrlSrv] Listening on TCP port %u\r\n", (unsigned)m_port);
    return true;
}

void ControlServer::stop()
{
    for (int i = 0; i < APP_CTRL_MAX_CLIENTS; ++i)
    {
        if (m_sessions[i].inUse)
            closeSession(&m_sessions[i], false);
    }

    if (m_listenPcb)
    {
        tcp_arg(m_listenPcb, NULL);
        tcp_accept(m_listenPcb, NULL);
        tcp_close(m_listenPcb);
        m_listenPcb = NULL;
    }
}

// ============================================================
// Session Pool Management
// ============================================================
ControlServer::Session* ControlServer::allocSession()
{
    for (int i = 0; i < APP_CTRL_MAX_CLIENTS; ++i)
    {
        if (!m_sessions[i].inUse)
        {
            memset(&m_sessions[i], 0, sizeof(Session));
            m_sessions[i].server = this;
            m_sessions[i].inUse  = true;
            return &m_sessions[i];
        }
    }
    return NULL;
}

void ControlServer::releaseBinaryTx(Session* sess)
{
    if (!sess)
        return;

    if (sess->binOwnedBuf)
    {
        free(sess->binOwnedBuf);
        sess->binOwnedBuf = NULL;
    }
    sess->binPtr       = NULL;
    sess->binRemaining = 0;
}

bool ControlServer::closeSession(Session* sess, bool abortPcb)
{
    if (!sess)
        return false;

    releaseBinaryTx(sess);

    struct tcp_pcb* pcb = sess->pcb;
    sess->pcb           = NULL;
    sess->inUse         = false;
    sess->authenticated = false;
    sess->lineLen       = 0;
    sess->lineOverflow  = false;
    sess->idleTicks     = 0;

    if (!pcb)
        return false;

    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_poll(pcb, NULL, 0);
    tcp_err(pcb, NULL);

    if (abortPcb)
    {
        tcp_abort(pcb);
        return true;
    }

    if (tcp_close(pcb) != ERR_OK)
    {
        tcp_abort(pcb);
        return true;
    }

    return false;
}

void ControlServer::sendResponse(Session* sess, const char* msg)
{
    if (!sess || !sess->pcb || !msg)
        return;

    size_t len = strlen(msg);
    if (len == 0)
        return;

    if (tcp_sndbuf(sess->pcb) < len)
        return;

    if (tcp_write(sess->pcb, msg, (u16_t)len, TCP_WRITE_FLAG_COPY) == ERR_OK)
        tcp_output(sess->pcb);
}

void ControlServer::pumpBinaryTx(Session* sess)
{
    if (!sess || !sess->pcb || sess->binRemaining == 0 || !sess->binPtr)
        return;

    bool wroteAny = false;
    while (sess->binRemaining > 0)
    {
        u16_t sndbuf = tcp_sndbuf(sess->pcb);
        if (sndbuf == 0)
            break;

        u16_t chunk = (sndbuf > 8192U) ? 8192U : sndbuf;
        if (static_cast<size_t>(chunk) > sess->binRemaining)
            chunk = static_cast<u16_t>(sess->binRemaining);

        err_t err = tcp_write(sess->pcb, sess->binPtr, chunk, TCP_WRITE_FLAG_COPY);
        if (err == ERR_OK)
        {
            sess->binPtr       += chunk;
            sess->binRemaining -= chunk;
            wroteAny            = true;
        }
        else if (err == ERR_MEM)
        {
            break;
        }
        else
        {
            xil_printf("[CtrlSrv] Binary tcp_write failed: %d\r\n", (int)err);
            releaseBinaryTx(sess);
            return;
        }
    }

    if (wroteAny)
    {
        sess->idleTicks = 0;
        tcp_output(sess->pcb);
    }

    if (sess->binRemaining == 0)
    {
        // All bytes copied into lwIP TX queue; safe to free temporary snapshot buffer
        releaseBinaryTx(sess);
        xil_printf("[CtrlSrv] Framebuffer transfer complete\r\n");
    }
}

// ============================================================
// lwIP Static Callbacks
// ============================================================
err_t ControlServer::acceptCallback(void* arg, struct tcp_pcb* newpcb, err_t err)
{
    ControlServer* self = static_cast<ControlServer*>(arg);
    if (!self)
    {
        if (newpcb)
            tcp_abort(newpcb);
        return ERR_ABRT;
    }
    return self->onAccept(newpcb, err);
}

err_t ControlServer::recvCallback(void* arg, struct tcp_pcb* tpcb, struct pbuf* p, err_t err)
{
    Session* sess = static_cast<Session*>(arg);
    if (!sess || !sess->server)
    {
        if (p)
            pbuf_free(p);
        tcp_abort(tpcb);
        return ERR_ABRT;
    }
    return sess->server->onRecv(sess, tpcb, p, err);
}

err_t ControlServer::sentCallback(void* arg, struct tcp_pcb* tpcb, u16_t len)
{
    Session* sess = static_cast<Session*>(arg);
    if (!sess || !sess->server)
        return ERR_OK;
    return sess->server->onSent(sess, tpcb, len);
}

err_t ControlServer::pollCallback(void* arg, struct tcp_pcb* tpcb)
{
    Session* sess = static_cast<Session*>(arg);
    if (!sess || !sess->server)
    {
        tcp_abort(tpcb);
        return ERR_ABRT;
    }
    return sess->server->onPoll(sess, tpcb);
}

void ControlServer::errCallback(void* arg, err_t err)
{
    Session* sess = static_cast<Session*>(arg);
    if (sess && sess->server)
        sess->server->onErr(sess, err);
}

// ============================================================
// lwIP Instance Handlers
// ============================================================
err_t ControlServer::onAccept(struct tcp_pcb* newpcb, err_t err)
{
    if (err != ERR_OK || newpcb == NULL)
        return ERR_VAL;

    Session* sess = allocSession();
    if (!sess)
    {
        xil_printf("[CtrlSrv] Max clients reached, rejecting connection\r\n");
        const char* busyMsg = "ERR Server busy\r\n";
        tcp_write(newpcb, busyMsg, (u16_t)strlen(busyMsg), TCP_WRITE_FLAG_COPY);
        tcp_output(newpcb);
        if (tcp_close(newpcb) != ERR_OK)
        {
            tcp_abort(newpcb);
            return ERR_ABRT;
        }
        return ERR_OK;
    }

    sess->pcb = newpcb;
    tcp_nagle_disable(newpcb);
    tcp_arg(newpcb, sess);
    tcp_recv(newpcb, recvCallback);
    tcp_sent(newpcb, sentCallback);
    tcp_poll(newpcb, pollCallback, 2);  // ~1s interval
    tcp_err(newpcb, errCallback);

    xil_printf("[CtrlSrv] Client connected\r\n");
    sendResponse(sess, "OK Vanadium Control Server Ready. Authenticate with: AUTH <pin>\r\n");
    return ERR_OK;
}

err_t ControlServer::onRecv(Session* sess, struct tcp_pcb* tpcb, struct pbuf* p, err_t err)
{
    if (err != ERR_OK)
    {
        if (p)
            pbuf_free(p);
        bool aborted = closeSession(sess, true);
        return aborted ? ERR_ABRT : err;
    }

    if (p == NULL)
    {
        xil_printf("[CtrlSrv] Client disconnected\r\n");
        bool aborted = closeSession(sess, false);
        return aborted ? ERR_ABRT : ERR_OK;
    }

    sess->idleTicks = 0;

    // Copy incoming pbuf chain byte-by-byte into line buffer
    bool keepOpen = true;
    const u16_t totalLen = p->tot_len;

    for (struct pbuf* q = p; q != NULL && keepOpen; q = q->next)
    {
        const char* data = static_cast<const char*>(q->payload);
        for (u16_t i = 0; i < q->len && keepOpen; ++i)
        {
            char ch = data[i];
            if (ch == '\r')
                continue;

            if (ch == '\n')
            {
                if (sess->lineOverflow)
                {
                    sendResponse(sess, "ERR Line too long\r\n");
                }
                else
                {
                    sess->lineBuf[sess->lineLen] = '\0';
                    keepOpen = processLine(sess, sess->lineBuf);
                }
                sess->lineLen      = 0;
                sess->lineOverflow = false;
            }
            else if (!sess->lineOverflow)
            {
                if (sess->lineLen < (sizeof(sess->lineBuf) - 1))
                    sess->lineBuf[sess->lineLen++] = ch;
                else
                    sess->lineOverflow = true;
            }
        }
    }

    pbuf_free(p);

    if (!keepOpen)
    {
        bool aborted = closeSession(sess, false);
        return aborted ? ERR_ABRT : ERR_OK;
    }

    tcp_recved(tpcb, totalLen);
    return ERR_OK;
}

err_t ControlServer::onSent(Session* sess, struct tcp_pcb* tpcb, u16_t len)
{
    (void)tpcb;
    (void)len;
    if (sess && sess->binRemaining > 0)
    {
        sess->idleTicks = 0;
        pumpBinaryTx(sess);
    }
    return ERR_OK;
}

err_t ControlServer::onPoll(Session* sess, struct tcp_pcb* tpcb)
{
    (void)tpcb;
    if (sess && sess->binRemaining > 0)
    {
        pumpBinaryTx(sess);
        return ERR_OK;
    }
#if APP_CTRL_IDLE_TIMEOUT_TICKS > 0
    if (++sess->idleTicks >= (APP_CTRL_IDLE_TIMEOUT_TICKS / 2))
    {
        xil_printf("[CtrlSrv] Closing idle client session\r\n");
        sendResponse(sess, "ERR Idle timeout\r\n");
        bool aborted = closeSession(sess, false);
        return aborted ? ERR_ABRT : ERR_OK;
    }
#else
    (void)sess;
#endif
    return ERR_OK;
}

void ControlServer::onErr(Session* sess, err_t err)
{
    xil_printf("[CtrlSrv] TCP error on client session: %d\r\n", (int)err);
    // lwIP has already freed the pcb before calling tcp_err
    releaseBinaryTx(sess);
    sess->pcb           = NULL;
    sess->inUse         = false;
    sess->authenticated = false;
    sess->lineLen       = 0;
    sess->lineOverflow  = false;
    sess->idleTicks     = 0;
}

// ============================================================
// Command Parser & Dispatcher
// ============================================================
bool ControlServer::verifyPin(const char* candidate) const
{
    if (!candidate)
        return false;

    size_t expectedLen = strlen(m_accessPin);
    size_t actualLen   = strlen(candidate);
    if (expectedLen == 0)
        return true;

    // Constant-time comparison to avoid timing leaks
    unsigned char diff = (expectedLen != actualLen) ? 1U : 0U;
    size_t minLen = (expectedLen < actualLen) ? expectedLen : actualLen;
    for (size_t i = 0; i < minLen; ++i)
        diff |= (unsigned char)(m_accessPin[i] ^ candidate[i]);

    return (diff == 0U);
}

bool ControlServer::processLine(Session* sess, char* line)
{
    rtrimLine(line);
    char* cursor = skipSpaces(line);
    if (*cursor == '\0')
        return true;

    char* cmd = nextToken(&cursor);
    if (!cmd)
        return true;

    // Unauthenticated commands: PING, HELP, QUIT/EXIT, AUTH
    if (strEqualsIgnoreCase(cmd, "PING"))
    {
        sendResponse(sess, "OK PONG\r\n");
        return true;
    }

    if (strEqualsIgnoreCase(cmd, "HELP"))
    {
        sendResponse(sess,
            "OK Commands: AUTH <pin> | CONNECT <host> [port] [password] | STOP | STATUS | FRAMEBUFFER | PING | QUIT\r\n");
        return true;
    }

    if (strEqualsIgnoreCase(cmd, "QUIT") || strEqualsIgnoreCase(cmd, "EXIT"))
    {
        sendResponse(sess, "OK Bye\r\n");
        return false;
    }

    if (strEqualsIgnoreCase(cmd, "AUTH"))
    {
        char* pin = nextToken(&cursor);
        if (!pin)
        {
            sendResponse(sess, "ERR Usage: AUTH <pin>\r\n");
            return true;
        }

        if (verifyPin(pin))
        {
            sess->authenticated = true;
            xil_printf("[CtrlSrv] Client authenticated\r\n");
            sendResponse(sess, "OK Authenticated\r\n");
        }
        else
        {
            xil_printf("[CtrlSrv] Authentication failed (invalid PIN)\r\n");
            sendResponse(sess, "ERR Invalid PIN\r\n");
        }
        return true;
    }

    // All remaining commands require authentication
    if (!sess->authenticated)
    {
        sendResponse(sess, "ERR Authentication required. Use: AUTH <pin>\r\n");
        return true;
    }

    if (strEqualsIgnoreCase(cmd, "CONNECT"))
    {
        char* host = nextToken(&cursor);
        if (!host)
        {
            sendResponse(sess, "ERR Usage: CONNECT <host> [port] [password]\r\n");
            return true;
        }

        uint16_t port = APP_VNC_DEFAULT_PORT;
        char* portTok = nextToken(&cursor);
        if (portTok)
        {
            char* endPtr = NULL;
            long parsed = strtol(portTok, &endPtr, 10);
            if (!endPtr || *endPtr != '\0' || parsed <= 0 || parsed > 65535)
            {
                sendResponse(sess, "ERR Invalid port number (expected 1-65535)\r\n");
                return true;
            }
            port = (uint16_t)parsed;
        }

        // Preserve any remaining text on the line as the VNC password
        const char* pass = skipSpaces(cursor);

        if (!m_cb.onConnectRequest)
        {
            sendResponse(sess, "ERR Connect handler unavailable\r\n");
            return true;
        }

        char errBuf[128];
        errBuf[0] = '\0';
        if (m_cb.onConnectRequest(host, port, pass, errBuf, sizeof(errBuf), m_cb.userData))
        {
            char resp[160];
            snprintf(resp, sizeof(resp), "OK Connecting to %s:%u\r\n", host, (unsigned)port);
            sendResponse(sess, resp);
        }
        else
        {
            char resp[160];
            snprintf(resp, sizeof(resp), "ERR %s\r\n", errBuf[0] ? errBuf : "Connect failed");
            sendResponse(sess, resp);
        }
        return true;
    }

    if (strEqualsIgnoreCase(cmd, "STOP") || strEqualsIgnoreCase(cmd, "DISCONNECT"))
    {
        if (m_cb.onStopRequest)
            m_cb.onStopRequest(m_cb.userData);
        sendResponse(sess, "OK Stopped\r\n");
        return true;
    }

    if (strEqualsIgnoreCase(cmd, "STATUS"))
    {
        char statusBuf[192];
        statusBuf[0] = '\0';
        if (m_cb.onStatusRequest)
            m_cb.onStatusRequest(statusBuf, sizeof(statusBuf), m_cb.userData);

        char resp[224];
        snprintf(resp, sizeof(resp), "OK %s\r\n", statusBuf[0] ? statusBuf : "STANDBY");
        sendResponse(sess, resp);
        return true;
    }

    if (strEqualsIgnoreCase(cmd, "FRAMEBUFFER") ||
        strEqualsIgnoreCase(cmd, "CAPTURE") ||
        strEqualsIgnoreCase(cmd, "SCREENSHOT"))
    {
        if (sess->binRemaining > 0)
        {
            sendResponse(sess, "ERR Framebuffer transfer already in progress\r\n");
            return true;
        }

        if (!m_cb.onFramebufferRequest)
        {
            sendResponse(sess, "ERR Framebuffer handler unavailable\r\n");
            return true;
        }

        const uint32_t* fb = NULL;
        uint16_t w = 0, h = 0;
        if (!m_cb.onFramebufferRequest(&fb, &w, &h, m_cb.userData) || !fb || w == 0 || h == 0)
        {
            sendResponse(sess, "ERR Framebuffer unavailable\r\n");
            return true;
        }

        const size_t totalBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * sizeof(uint32_t);
        char hdr[96];
        int hdrLen = snprintf(hdr, sizeof(hdr), "OK FRAMEBUFFER %u %u XRGB8888 %u\r\n",
                              (unsigned)w, (unsigned)h, (unsigned)totalBytes);
        if (hdrLen <= 0 || tcp_sndbuf(sess->pcb) < static_cast<u16_t>(hdrLen))
        {
            sendResponse(sess, "ERR TX buffer busy\r\n");
            return true;
        }

        // Snapshot the active framebuffer into a temporary heap buffer for tear-free capture
        uint8_t* snap = static_cast<uint8_t*>(malloc(totalBytes));
        if (snap)
        {
            memcpy(snap, fb, totalBytes);
            sess->binOwnedBuf = snap;
            sess->binPtr      = snap;
        }
        else
        {
            sess->binOwnedBuf = NULL;
            sess->binPtr      = reinterpret_cast<const uint8_t*>(fb);
        }

        if (tcp_write(sess->pcb, hdr, static_cast<u16_t>(hdrLen), TCP_WRITE_FLAG_COPY) != ERR_OK)
        {
            releaseBinaryTx(sess);
            sendResponse(sess, "ERR Failed to queue framebuffer header\r\n");
            return true;
        }

        xil_printf("[CtrlSrv] Streaming framebuffer (%ux%u, %u bytes)\r\n",
                   (unsigned)w, (unsigned)h, (unsigned)totalBytes);
        sess->binRemaining = totalBytes;
        pumpBinaryTx(sess);
        return true;
    }

    sendResponse(sess, "ERR Unknown command. Send HELP for usage\r\n");
    return true;
}
