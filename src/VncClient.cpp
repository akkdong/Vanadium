// VncClient.cpp (lwIP Raw API bare-metal port, no SDL/OS dependency)
//

#include <string.h>
#include <limits.h>

#include "VncClient.h"
#include "DisplayDriver.h"
#include "PerfStats.h"

extern "C" {
#include "xil_printf.h"
#include "lwip/priv/tcp_priv.h"
}
#include "encrypt/d3des.h"
#include "zlib_inflate.h"
#include "zrle_decode.h"
#include "tight_decode.h"

#if USE_JPEGLIB
#include "jpeglib.h"
#elif LV_USE_TJPGD
#include "src/libs/tjpgd/tjpgd.h"
#endif

#if LWIP_DNS
#include "lwip/dns.h"
#endif


#define USE_RAW_ENCODING    0
#define USE_TIGHT_ENCODING  1
#define USE_ZRLE_ENCODING   2
#ifndef VNC_ENCODING
#define VNC_ENCODING        USE_TIGHT_ENCODING
#endif

// Enable Tight JPEG sub-encoding when TJpgDec or libjpeg is available
#ifndef ENABLE_JPEG_COMPRESSION
#if USE_JPEGLIB || LV_USE_TJPGD
#define ENABLE_JPEG_COMPRESSION 1
#else
#define ENABLE_JPEG_COMPRESSION 0
#endif
#endif

// Tight JPEG quality level (0..9; 7 balances visual clarity without block artifacts)
#ifndef VNC_JPEG_QUALITY
#define VNC_JPEG_QUALITY        7
#endif

// RFB compression level pseudo-encoding (0..9).
// TightVNC level 6 (default: maxRectSize=16384) enables Tight JPEG without the
// excessive palette/zlib micro-splitting observed at level 9.
#ifndef VNC_COMPRESSION_LEVEL
#define VNC_COMPRESSION_LEVEL   6
#endif

// Enable 1-deep pipelining of incremental FramebufferUpdateRequest messages
#ifndef VNC_ENABLE_FBU_PIPELINE
#define VNC_ENABLE_FBU_PIPELINE 1
#endif


// ============================================================
// Big-endian wire helpers (alignment-safe for bare-metal MCUs)
// ============================================================
static inline uint16_t read_be16(const uint8_t* p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t read_be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  |
           ((uint32_t)p[3]);
}

static inline void write_be16(uint8_t* p, uint16_t v)
{
    p[0] = (uint8_t)((v >> 8) & 0xFF);
    p[1] = (uint8_t)(v & 0xFF);
}

static inline void write_be32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xFF);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8)  & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

#if !USE_JPEGLIB && LV_USE_TJPGD
// 8-byte aligned working memory pool for TJpgDec (JD_FASTDECODE=2, HUFF_BIT=8, JD_SZBUF=1024 needs ~5.5 KB)
static uint64_t s_tjpgdPool[16384 / sizeof(uint64_t)];

struct TjpgdMemCtx
{
    const uint8_t* data;
    size_t         len;
    size_t         pos;
};

static size_t tjpgdInputCb(JDEC* jd, uint8_t* buf, size_t nbyte)
{
    TjpgdMemCtx* ctx = static_cast<TjpgdMemCtx*>(jd->device);
    size_t remain = ctx->len - ctx->pos;
    if (nbyte > remain)
        nbyte = remain;
    if (buf && nbyte > 0)
        memcpy(buf, ctx->data + ctx->pos, nbyte);
    ctx->pos += nbyte;
    return nbyte;
}
#endif


// ============================================================
// Custom zlib allocator for miniz / bare-metal builds
// ============================================================
#if !USE_ZLIB
static void* custom_zalloc(void* opaque, size_t items, size_t size)
{
    (void)opaque;
    void* ptr = VNC_MALLOC(items * size);
    if (!ptr)
    {
        LV_LOG_ERROR("custom_zalloc(%lu) failed\n", (unsigned long)(size * items));
    }
    return ptr;
}

static void custom_zfree(void* opaque, void* ptr)
{
    (void)opaque;
    if (ptr)
        VNC_FREE(ptr);
}
#endif


// ============================================================
// Constructor / Destructor / Callbacks
// ============================================================
VncClient::VncClient(const Callbacks* callbacks)
    : m_port(5900)
    , m_pcb(NULL)
    , m_pcbAborted(false)
    , m_state(STATE_IDLE)
    , m_started(false)
    , m_eventSent(false)
    , m_needUpdate(false)
    , m_fbuInFlight(0)
    , m_errno(ERROR_NONE)
    , m_updateCount(0)
    , m_pollTicks(0)
    , m_txHead(0)
    , m_txLen(0)
    , m_rxDst(NULL)
    , m_rxExpected(0)
    , m_rxReceived(0)
    , m_nsec(0)
    , m_nameLen(0)
    , m_nameBuf(NULL)
    , bpp(0)
    , fbw(0)
    , fbh(0)
    , fb(NULL)
    , fb_pixels(0)
    , rbuf_ptr(NULL)
    , rbuf_len(0)
    , temp_ptr(NULL)
    , temp_len(0)
    , m_fbuRectsRemaining(0)
    , m_rx(0)
    , m_ry(0)
    , m_rw(0)
    , m_rh(0)
    , m_encoding(0)
    , m_zrleLen(0)
    , m_dirtyValid(false)
    , m_dirtyX1(0)
    , m_dirtyY1(0)
    , m_dirtyX2(0)
    , m_dirtyY2(0)
    , m_fbuEndTicks(0)
    , m_fbuStartTicks(0)
    , m_zstrmInit(false)
{
    memset(&m_cb, 0, sizeof(m_cb));
    if (callbacks)
        m_cb = *callbacks;

    memset(m_addr, 0, sizeof(m_addr));
    memset(m_pass, 0, sizeof(m_pass));
    memset(&fmt, 0, sizeof(fmt));
    memset(&m_tight, 0, sizeof(m_tight));
    memset(m_zstrm, 0, sizeof(m_zstrm));
}

VncClient::~VncClient()
{
    cleanup();
}

void VncClient::setCallbacks(const Callbacks* callbacks)
{
    if (callbacks)
        m_cb = *callbacks;
    else
        memset(&m_cb, 0, sizeof(m_cb));
}

void VncClient::notifyEvent(EventType_e event, Error_e error)
{
    if (m_cb.onEvent)
        m_cb.onEvent(this, event, error, m_cb.userData);
}


// ============================================================
// Public Control API
// ============================================================
bool VncClient::connectToServer(const char* addr, unsigned short port, const char* pass)
{
    if (!addr || !addr[0])
        return false;

    if (m_pcb != NULL || m_state != STATE_IDLE)
        reset();

    strncpy(m_addr, addr, sizeof(m_addr) - 1);
    m_addr[sizeof(m_addr) - 1] = '\0';
    m_port = port;

    if (pass)
    {
        strncpy(m_pass, pass, sizeof(m_pass) - 1);
        m_pass[sizeof(m_pass) - 1] = '\0';
    }
    else
    {
        m_pass[0] = '\0';
    }

    m_errno       = ERROR_NONE;
    m_started     = false;
    m_eventSent   = false;
    m_needUpdate  = false;
    m_fbuInFlight = 0;
    m_pcbAborted  = false;
    m_updateCount = 0;
    m_pollTicks   = 0;
    m_txHead      = 0;
    m_txLen       = 0;

    LV_LOG_INFO("VncClient::connectToServer(%s, %u)\n", m_addr, (unsigned)m_port);

    m_pcb = tcp_new();
    if (!m_pcb)
    {
        LV_LOG_ERROR("tcp_new() failed\n");
        m_errno = ERROR_SOCKET_FAILED;
        m_eventSent = true;
        notifyEvent(EVENT_CLIENT_FAILED, ERROR_SOCKET_FAILED);
        return false;
    }

    tcp_arg(m_pcb, this);
    tcp_err(m_pcb, tcpErrCallback);
    tcp_poll(m_pcb, tcpPollCallback, VNC_LWIP_POLL_INTERVAL);

    ip_addr_t remoteIp;
    if (ipaddr_aton(m_addr, &remoteIp))
    {
        return startTcpConnect(&remoteIp);
    }

#if LWIP_DNS
    m_state = STATE_DNS_RESOLVING;
    err_t derr = dns_gethostbyname(m_addr, &remoteIp, dnsFoundCallback, this);
    if (derr == ERR_OK)
    {
        return startTcpConnect(&remoteIp);
    }
    else if (derr == ERR_INPROGRESS)
    {
        LV_LOG_INFO("Resolving hostname: %s\n", m_addr);
        return true;
    }
    else
    {
        LV_LOG_ERROR("dns_gethostbyname(%s) failed: %d\n", m_addr, (int)derr);
        failConnection(ERROR_CONNECT_FAILED);
        return false;
    }
#else
    LV_LOG_ERROR("Invalid IP address (LWIP_DNS disabled): %s\n", m_addr);
    failConnection(ERROR_CONNECT_FAILED);
    return false;
#endif
}

void VncClient::disconnect()
{
    if (m_pcb != NULL || (m_state != STATE_IDLE && m_state != STATE_CLOSED))
    {
        LV_LOG_INFO("Close VNC lwIP TCP connection\n");
        finishConnection();
    }
}

void VncClient::reset()
{
    LV_LOG_INFO("VncClient::reset()\n");
    cleanup();
}

void VncClient::poll()
{
    if (!m_pcb)
        return;

    if (m_txLen > 0)
        flushTx();

    if (m_needUpdate && m_started && m_fbuInFlight == 0 && m_txLen == 0)
    {
        trySendUpdateRequest(m_updateCount == 0);
    }

    // Flush any pending lwIP delayed ACK immediately after an Ethernet RX burst finishes
    // to prevent up to 250ms Nagle + Delayed-ACK stalls with the VNC server.
    if (m_pcb && (m_pcb->flags & TF_ACK_DELAY))
    {
        tcp_clear_flags(m_pcb, TF_ACK_DELAY);
        tcp_ack_now(m_pcb);
        tcp_output(m_pcb);
    }
}


// ============================================================
// lwIP Static Callbacks
// ============================================================
err_t VncClient::tcpConnectedCallback(void* arg, struct tcp_pcb* tpcb, err_t err)
{
    VncClient* client = static_cast<VncClient*>(arg);
    if (!client)
    {
        tcp_abort(tpcb);
        return ERR_ABRT;
    }
    return client->onConnected(tpcb, err);
}

err_t VncClient::tcpRecvCallback(void* arg, struct tcp_pcb* tpcb, struct pbuf* p, err_t err)
{
    VncClient* client = static_cast<VncClient*>(arg);
    if (!client)
    {
        if (p)
            pbuf_free(p);
        tcp_abort(tpcb);
        return ERR_ABRT;
    }
    return client->onRecv(tpcb, p, err);
}

err_t VncClient::tcpSentCallback(void* arg, struct tcp_pcb* tpcb, u16_t len)
{
    VncClient* client = static_cast<VncClient*>(arg);
    if (!client)
        return ERR_OK;
    return client->onSent(tpcb, len);
}

err_t VncClient::tcpPollCallback(void* arg, struct tcp_pcb* tpcb)
{
    VncClient* client = static_cast<VncClient*>(arg);
    if (!client)
    {
        tcp_abort(tpcb);
        return ERR_ABRT;
    }
    return client->onPoll(tpcb);
}

void VncClient::tcpErrCallback(void* arg, err_t err)
{
    VncClient* client = static_cast<VncClient*>(arg);
    if (client)
        client->onErr(err);
}

#if LWIP_DNS
void VncClient::dnsFoundCallback(const char* name, const ip_addr_t* ipaddr, void* arg)
{
    (void)name;
    VncClient* client = static_cast<VncClient*>(arg);
    if (!client || client->m_state != STATE_DNS_RESOLVING || !client->m_pcb)
        return;

    if (!ipaddr)
    {
        LV_LOG_ERROR("DNS resolution failed for %s\n", client->m_addr);
        client->failConnection(ERROR_CONNECT_FAILED);
        return;
    }

    client->startTcpConnect(ipaddr);
}
#endif


// ============================================================
// lwIP Instance Callback Handlers
// ============================================================
bool VncClient::startTcpConnect(const ip_addr_t* ipaddr)
{
    if (!m_pcb || !ipaddr)
        return false;

    m_state = STATE_CONNECTING;
    m_pollTicks = 0;

    err_t err = tcp_connect(m_pcb, ipaddr, m_port, tcpConnectedCallback);
    if (err != ERR_OK)
    {
        LV_LOG_ERROR("tcp_connect failed: err(%d)\n", (int)err);
        failConnection(ERROR_CONNECT_FAILED);
        return false;
    }

    return true;
}

err_t VncClient::onConnected(struct tcp_pcb* tpcb, err_t err)
{
    if (tpcb != m_pcb)
        return ERR_OK;

    if (err != ERR_OK)
    {
        LV_LOG_ERROR("TCP connect callback error: %d\n", (int)err);
        bool aborted = failConnection(ERROR_CONNECT_FAILED);
        return aborted ? ERR_ABRT : ERR_OK;
    }

    LV_LOG_INFO("Connected to VNC Server: %s:#%u\n", m_addr, (unsigned)m_port);

    tcp_nagle_disable(tpcb);
    tcp_recv(tpcb, tcpRecvCallback);
    tcp_sent(tpcb, tcpSentCallback);

    m_pollTicks = 0;

    // RFB Handshake step 1: wait for 12-byte protocol version string
    expectBytes(m_hdrBuf, 12, STATE_HS_VERSION);
    return ERR_OK;
}

err_t VncClient::onRecv(struct tcp_pcb* tpcb, struct pbuf* p, err_t err)
{
    if (tpcb != m_pcb)
    {
        if (p)
            pbuf_free(p);
        return ERR_OK;
    }

    if (err != ERR_OK)
    {
        LV_LOG_ERROR("tcp_recv error: %d\n", (int)err);
        if (p)
            pbuf_free(p);
        bool aborted = m_started ? finishConnection() : failConnection(ERROR_HANDSHAKE_FAILED);
        return aborted ? ERR_ABRT : err;
    }

    if (p == NULL)
    {
        LV_LOG_WARN("VNC server closed connection\n");
        bool aborted = m_started ? finishConnection() : failConnection(ERROR_HANDSHAKE_FAILED);
        return aborted ? ERR_ABRT : ERR_OK;
    }

    m_pollTicks = 0;
    m_pcbAborted = false;

    const u16_t totalLen = p->tot_len;
#if APP_ENABLE_PERF_STATS
    uint64_t rxT0 = PerfStats::nowTicks();
    PerfStats::addVncRxBytes(totalLen);
#endif
    bool ok = true;

    for (struct pbuf* q = p; q != NULL && ok; q = q->next)
    {
        if (q->len > 0)
        {
            ok = feedData(static_cast<const uint8_t*>(q->payload), q->len);
        }
    }

    pbuf_free(p);

    if (!ok)
    {
#if APP_ENABLE_PERF_STATS
        PerfStats::addVncRecvTicks(PerfStats::nowTicks() - rxT0);
#endif
        return m_pcbAborted ? ERR_ABRT : ERR_OK;
    }

    // Acknowledge processed bytes to reopen TCP receive window
    if (m_pcb == tpcb)
    {
        tcp_recved(tpcb, totalLen);
        if (m_txLen > 0)
            flushTx();
    }

#if APP_ENABLE_PERF_STATS
    PerfStats::addVncRecvTicks(PerfStats::nowTicks() - rxT0);
#endif
    return ERR_OK;
}

err_t VncClient::onSent(struct tcp_pcb* tpcb, u16_t len)
{
    (void)len;
    if (tpcb != m_pcb)
        return ERR_OK;

    if (m_txLen > 0)
        flushTx();

    if (m_needUpdate && m_started && m_fbuInFlight == 0 && m_txLen == 0)
    {
        trySendUpdateRequest(m_updateCount == 0);
    }

    return ERR_OK;
}

err_t VncClient::onPoll(struct tcp_pcb* tpcb)
{
    if (tpcb != m_pcb)
        return ERR_OK;

    if (m_txLen > 0)
        flushTx();

    if (m_needUpdate && m_started && m_fbuInFlight == 0 && m_txLen == 0)
    {
        trySendUpdateRequest(m_updateCount == 0);
    }

#if VNC_LWIP_CONNECT_TIMEOUT > 0
    if (!m_started && m_state != STATE_IDLE && m_state != STATE_CLOSED)
    {
        if (++m_pollTicks >= VNC_LWIP_CONNECT_TIMEOUT)
        {
            LV_LOG_ERROR("VNC connect/handshake timed out\n");
            Error_e code = (m_state <= STATE_CONNECTING) ? ERROR_CONNECT_FAILED : ERROR_HANDSHAKE_FAILED;
            bool aborted = failConnection(code);
            return aborted ? ERR_ABRT : ERR_OK;
        }
    }
#endif

    return ERR_OK;
}

void VncClient::onErr(err_t err)
{
    LV_LOG_ERROR("lwIP TCP error callback: %d\n", (int)err);

    // IMPORTANT: lwIP has already freed the tcp_pcb before invoking tcp_err.
    // Never call tcp_close() or tcp_abort() on m_pcb here.
    m_pcb = NULL;

    bool wasStarted = m_started;
    Error_e code = (m_state <= STATE_CONNECTING) ? ERROR_CONNECT_FAILED : ERROR_HANDSHAKE_FAILED;

    cleanup();

    if (!m_eventSent)
    {
        m_eventSent = true;
        if (wasStarted)
        {
            notifyEvent(EVENT_CLIENT_FINISHED, ERROR_NONE);
        }
        else
        {
            m_errno = code;
            notifyEvent(EVENT_CLIENT_FAILED, code);
        }
    }
}


// ============================================================
// Connection Closing & Cleanup
// ============================================================
bool VncClient::closePcb(bool abortPcb)
{
    if (!m_pcb)
        return false;

    struct tcp_pcb* pcb = m_pcb;
    m_pcb = NULL;

    tcp_arg(pcb, NULL);
    tcp_recv(pcb, NULL);
    tcp_sent(pcb, NULL);
    tcp_err(pcb, NULL);
    tcp_poll(pcb, NULL, 0);

    if (abortPcb)
    {
        tcp_abort(pcb);
        m_pcbAborted = true;
        return true;
    }

    err_t err = tcp_close(pcb);
    if (err != ERR_OK)
    {
        tcp_abort(pcb);
        m_pcbAborted = true;
        return true;
    }

    return false;
}

bool VncClient::failConnection(Error_e errCode)
{
    bool aborted = closePcb(true);
    m_errno = errCode;
    cleanup();

    if (!m_eventSent)
    {
        m_eventSent = true;
        notifyEvent(EVENT_CLIENT_FAILED, errCode);
    }

    return aborted;
}

bool VncClient::finishConnection()
{
    bool aborted = closePcb(false);
    cleanup();

    if (!m_eventSent)
    {
        m_eventSent = true;
        notifyEvent(EVENT_CLIENT_FINISHED, ERROR_NONE);
    }

    return aborted;
}

void VncClient::freeTightBuffers()
{
    if (m_tight.dataBuf && m_tight.dataOwned)
        VNC_FREE(m_tight.dataBuf);
    m_tight.dataBuf = NULL;
    m_tight.dataOwned = false;

    if (m_tight.compBuf && m_tight.compOwned)
        VNC_FREE(m_tight.compBuf);
    m_tight.compBuf = NULL;
    m_tight.compOwned = false;
}

void VncClient::cleanup()
{
    LV_LOG("VncClient::cleanup()\n");

    if (m_pcb)
        closePcb(false);

    if (m_zstrmInit)
    {
        for (size_t i = 0; i < sizeof(m_zstrm) / sizeof(m_zstrm[0]); ++i)
            inflateEnd(&m_zstrm[i]);
        m_zstrmInit = false;
    }

    freeTightBuffers();

    if (m_nameBuf)
    {
        VNC_FREE(m_nameBuf);
        m_nameBuf = NULL;
    }
    m_nameLen = 0;

    if (fb)
    {
        VNC_FREE(fb);
        fb = NULL;
    }
    fb_pixels = 0;

    if (rbuf_ptr)
    {
        VNC_FREE(rbuf_ptr);
        rbuf_ptr = NULL;
    }
    rbuf_len = 0;

    if (temp_ptr)
    {
        VNC_FREE(temp_ptr);
        temp_ptr = NULL;
    }
    temp_len = 0;

    m_rxDst      = NULL;
    m_rxExpected = 0;
    m_rxReceived = 0;
    m_txHead     = 0;
    m_txLen      = 0;
    m_needUpdate    = false;
    m_fbuInFlight   = 0;
    m_started       = false;
    m_dirtyValid    = false;
    m_fbuEndTicks   = 0;
    m_fbuStartTicks = 0;
    m_state         = STATE_CLOSED;
}


// ============================================================
// Non-blocking TX Queue (lwIP tcp_write / tcp_output)
// ============================================================
bool VncClient::enqueueTx(const uint8_t* data, size_t len)
{
    if (!m_pcb || !data || len == 0)
        return false;

    if (m_txLen + len > sizeof(m_txBuf))
    {
        if (!flushTx())
            return false;
        if (m_txLen + len > sizeof(m_txBuf))
        {
            LV_LOG_ERROR("lwIP TX buffer overflow (%u + %u > %u)\n",
                         (unsigned)m_txLen, (unsigned)len, (unsigned)sizeof(m_txBuf));
            return false;
        }
    }

    if (m_txHead + m_txLen + len > sizeof(m_txBuf))
    {
        if (m_txLen > 0 && m_txHead > 0)
            memmove(m_txBuf, m_txBuf + m_txHead, m_txLen);
        m_txHead = 0;
    }

    memcpy(m_txBuf + m_txHead + m_txLen, data, len);
    m_txLen += len;

    return flushTx();
}

bool VncClient::flushTx()
{
    if (!m_pcb)
        return false;

    bool wroteAny = false;

    while (m_txLen > 0)
    {
        u16_t sndbuf = tcp_sndbuf(m_pcb);
        if (sndbuf == 0)
            break;

        u16_t chunk = (m_txLen < (size_t)sndbuf) ? (u16_t)m_txLen : sndbuf;
        err_t err = tcp_write(m_pcb, m_txBuf + m_txHead, chunk, TCP_WRITE_FLAG_COPY);
        if (err == ERR_OK)
        {
            m_txHead += chunk;
            m_txLen  -= chunk;
            if (m_txLen == 0)
                m_txHead = 0;
            wroteAny = true;
        }
        else if (err == ERR_MEM)
        {
            break;
        }
        else
        {
            LV_LOG_ERROR("tcp_write failed: %d\n", (int)err);
            return false;
        }
    }

    if (wroteAny)
    {
        err_t err = tcp_output(m_pcb);
        if (err != ERR_OK && err != ERR_MEM)
        {
            LV_LOG_ERROR("tcp_output failed: %d\n", (int)err);
            return false;
        }
    }

    return true;
}


// ============================================================
// Streaming RX State Machine Core
// ============================================================
void VncClient::expectBytes(uint8_t* dst, size_t len, ClientState_e nextState)
{
    m_rxDst      = dst;
    m_rxExpected = len;
    m_rxReceived = 0;
    m_state      = nextState;
}

bool VncClient::feedData(const uint8_t* data, size_t len)
{
    while (len > 0)
    {
        if (m_state == STATE_IDLE || m_state == STATE_CLOSED || m_rxExpected == 0)
            return false;

        size_t remain = m_rxExpected - m_rxReceived;
        size_t take   = (len < remain) ? len : remain;

        // m_rxDst == NULL discards bytes in-stream without allocating memory
        if (m_rxDst != NULL)
            memcpy(m_rxDst + m_rxReceived, data, take);

        data         += take;
        len          -= take;
        m_rxReceived += take;

        if (m_rxReceived == m_rxExpected)
        {
            if (!onStateDataReady())
                return false;
        }
    }

    return true;
}

bool VncClient::onStateDataReady()
{
    switch (m_state)
    {
    // --------------------------------------------------------
    // RFB 3.8 Handshake
    // --------------------------------------------------------
    case STATE_HS_VERSION:
    {
        m_hdrBuf[12] = '\0';
        LV_LOG("Protocol Version: %s\n", (char*)m_hdrBuf);

        const char* my_ver = "RFB 003.008\n";
        if (!enqueueTx((const uint8_t*)my_ver, 12))
        {
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        expectBytes(m_hdrBuf, 1, STATE_HS_SEC_COUNT);
        return true;
    }

    case STATE_HS_SEC_COUNT:
    {
        m_nsec = m_hdrBuf[0];
        if (m_nsec == 0)
        {
            LV_LOG_ERROR("Server reported 0 security types\n");
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        expectBytes(m_hdrBuf, m_nsec, STATE_HS_SEC_TYPES);
        return true;
    }

    case STATE_HS_SEC_TYPES:
    {
        bool have_none = false;
        bool have_vncauth = false;
        for (uint8_t i = 0; i < m_nsec; ++i)
        {
            if (m_hdrBuf[i] == 1)
                have_none = true;
            if (m_hdrBuf[i] == 2)
                have_vncauth = true;
        }

        uint8_t chosen = 0;
        if (have_vncauth && m_pass[0] != '\0')
            chosen = 2;
        else if (have_none)
            chosen = 1;
        else
        {
            LV_LOG_ERROR("No supported security type\n");
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        if (!enqueueTx(&chosen, 1))
        {
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        if (chosen == 2)
            expectBytes(m_hdrBuf, 16, STATE_HS_AUTH_CHALLENGE);
        else
            expectBytes(m_hdrBuf, 4, STATE_HS_SEC_RESULT);
        return true;
    }

    case STATE_HS_AUTH_CHALLENGE:
    {
        uint8_t response[16];
        encryptChallenge(m_hdrBuf, m_pass, response);
        if (!enqueueTx(response, 16))
        {
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        expectBytes(m_hdrBuf, 4, STATE_HS_SEC_RESULT);
        return true;
    }

    case STATE_HS_SEC_RESULT:
    {
        uint32_t result = read_be32(m_hdrBuf);
        if (result != 0)
        {
            LV_LOG_ERROR("Security failed, result=%u\n", (unsigned)result);
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        LV_LOG_INFO("Security OK\n");

        uint8_t shared = 1;
        if (!enqueueTx(&shared, 1))
        {
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        expectBytes(m_hdrBuf, sizeof(ServerInit), STATE_HS_SERVER_INIT);
        return true;
    }

    case STATE_HS_SERVER_INIT:
    {
        ServerInit si;
        memcpy(&si, m_hdrBuf, sizeof(ServerInit));

        fbw = lwip_ntohs(si.fb_width);
        fbh = lwip_ntohs(si.fb_height);
        fmt = si.fmt;
        fmt.red_max   = lwip_ntohs(fmt.red_max);
        fmt.green_max = lwip_ntohs(fmt.green_max);
        fmt.blue_max  = lwip_ntohs(fmt.blue_max);

        LV_LOG_INFO("Frame Resolution: %u x %u\n", (unsigned)fbw, (unsigned)fbh);
        LV_LOG_INFO("PixelFormat: BPP=%u, DEPTH=%u, ENDIAN=%s\n",
                    (unsigned)fmt.bpp, (unsigned)fmt.depth,
                    fmt.big_endian ? "Big" : "Little");
        xil_printf("[VNC] ServerInit %ux%u bpp=%u depth=%u be=%u tc=%u R=%u<<%u G=%u<<%u B=%u<<%u\r\n",
                   (unsigned)fbw, (unsigned)fbh,
                   (unsigned)fmt.bpp, (unsigned)fmt.depth,
                   (unsigned)fmt.big_endian, (unsigned)fmt.true_color,
                   (unsigned)fmt.red_max, (unsigned)fmt.red_shift,
                   (unsigned)fmt.green_max, (unsigned)fmt.green_shift,
                   (unsigned)fmt.blue_max, (unsigned)fmt.blue_shift);

        m_nameLen = lwip_ntohl(si.name_len);
        if (m_nameLen > (1u << 20))
        {
            LV_LOG_WARN("Desktop name too long: %u\n", (unsigned)m_nameLen);
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }

        if (m_nameLen > 0)
        {
            m_nameBuf = (char*)VNC_MALLOC(m_nameLen + 1);
            if (!m_nameBuf)
            {
                failConnection(ERROR_HANDSHAKE_FAILED);
                return false;
            }
            memset(m_nameBuf, 0, m_nameLen + 1);
            expectBytes((uint8_t*)m_nameBuf, m_nameLen, STATE_HS_DESKTOP_NAME);
            return true;
        }

        return completeHandshake();
    }

    case STATE_HS_DESKTOP_NAME:
    {
        if (m_nameBuf)
        {
            m_nameBuf[m_nameLen] = '\0';
            LV_LOG_INFO("Desktop: %s\n", m_nameBuf);
            VNC_FREE(m_nameBuf);
            m_nameBuf = NULL;
        }
        m_nameLen = 0;

        return completeHandshake();
    }

    // --------------------------------------------------------
    // Server-to-Client Message Dispatch
    // --------------------------------------------------------
    case STATE_MSG_TYPE:
    {
        uint8_t msgType = m_hdrBuf[0];
        switch (msgType)
        {
        case Message_FrameBufferUpdate:
#if APP_ENABLE_PERF_STATS
            m_fbuStartTicks = PerfStats::nowTicks();
            if (m_fbuEndTicks > 0 && m_fbuStartTicks >= m_fbuEndTicks)
                PerfStats::addFbuWaitTicks(m_fbuStartTicks - m_fbuEndTicks);
            m_fbuEndTicks = 0;
#endif
            m_dirtyValid = false;
            expectBytes(m_hdrBuf, 3, STATE_FBU_HEADER);
            return true;

        case Message_SetColourMapEntries:
            expectBytes(m_hdrBuf, 5, STATE_CMAP_HEADER);
            return true;

        case Message_Bell:
            expectBytes(m_hdrBuf, 1, STATE_MSG_TYPE);
            return true;

        case Message_ServerCutText:
            expectBytes(m_hdrBuf, 7, STATE_CUTTEXT_HEADER);
            return true;

        default:
            LV_LOG_ERROR("Unknown message type: %u\n", (unsigned)msgType);
            finishConnection();
            return false;
        }
    }

    // --------------------------------------------------------
    // SetColourMapEntries & ServerCutText (discarded in-stream)
    // --------------------------------------------------------
    case STATE_CMAP_HEADER:
    {
        uint16_t ncolors = read_be16(m_hdrBuf + 3);
        size_t bytes = (size_t)ncolors * 6;
        if (bytes > (1u << 20))
        {
            LV_LOG_ERROR("Oversized colour map\n");
            finishConnection();
            return false;
        }

        if (bytes > 0)
            expectBytes(NULL, bytes, STATE_CMAP_DATA);
        else
            expectBytes(m_hdrBuf, 1, STATE_MSG_TYPE);
        return true;
    }

    case STATE_CMAP_DATA:
        expectBytes(m_hdrBuf, 1, STATE_MSG_TYPE);
        return true;

    case STATE_CUTTEXT_HEADER:
    {
        uint32_t clen = read_be32(m_hdrBuf + 3);
        if (clen > (1u << 20))
        {
            LV_LOG_ERROR("Oversized server cut-text: %u bytes\n", (unsigned)clen);
            finishConnection();
            return false;
        }

        if (clen > 0)
            expectBytes(NULL, clen, STATE_CUTTEXT_DATA);
        else
            expectBytes(m_hdrBuf, 1, STATE_MSG_TYPE);
        return true;
    }

    case STATE_CUTTEXT_DATA:
        expectBytes(m_hdrBuf, 1, STATE_MSG_TYPE);
        return true;

    // --------------------------------------------------------
    // FramebufferUpdate & Rectangle Decoding
    // --------------------------------------------------------
    case STATE_FBU_HEADER:
    {
        m_fbuRectsRemaining = read_be16(m_hdrBuf + 1);
        if (m_fbuInFlight > 0)
            m_fbuInFlight--;

        if (m_updateCount <= 3)
        {
            xil_printf("[VNC t=%ums] FBU header #%u: %u rects\r\n",
                       (unsigned)DisplayDriver::getTicksMs(),
                       (unsigned)m_updateCount,
                       (unsigned)m_fbuRectsRemaining);
        }

#if VNC_ENABLE_FBU_PIPELINE
        // Pipeline the next incremental request as soon as the current FBU header arrives
        // so the VNC server can capture and encode Frame N+1 while Zynq decodes Frame N.
        if (m_fbuRectsRemaining > 0 && m_fbuInFlight == 0)
        {
            if (!trySendUpdateRequest(false))
            {
                finishConnection();
                return false;
            }
        }
#endif
        return startNextRect();
    }

    case STATE_FBU_RECT_HDR:
    {
        m_rx = read_be16(m_hdrBuf + 0);
        m_ry = read_be16(m_hdrBuf + 2);
        m_rw = read_be16(m_hdrBuf + 4);
        m_rh = read_be16(m_hdrBuf + 6);
        m_encoding = (int32_t)read_be32(m_hdrBuf + 8);

        if (!checkRectangle(m_rx, m_ry, m_rw, m_rh))
        {
            LV_LOG_ERROR("Rect out of bounds: %u,%u %ux%u (fb %u x %u)\n",
                         (unsigned)m_rx, (unsigned)m_ry,
                         (unsigned)m_rw, (unsigned)m_rh,
                         (unsigned)fbw, (unsigned)fbh);
            finishConnection();
            return false;
        }

        if (m_encoding == 0)
        {
            size_t pixBytes = (size_t)m_rw * (size_t)m_rh * (size_t)bpp;
            if (pixBytes > (size_t)rbuf_len)
            {
                LV_LOG_ERROR("Raw rect exceeds buffer: %u > %u\n",
                             (unsigned)pixBytes, (unsigned)rbuf_len);
                finishConnection();
                return false;
            }
            expectBytes(rbuf_ptr, pixBytes, STATE_RAW_DATA);
            return true;
        }
        else if (m_encoding == 1)
        {
            expectBytes(m_hdrBuf, 4, STATE_COPYRECT_DATA);
            return true;
        }
        else if (m_encoding == 7)
        {
            expectBytes(m_hdrBuf, 1, STATE_TIGHT_CTRL);
            return true;
        }
        else if (m_encoding == 16)
        {
            expectBytes(m_hdrBuf, 4, STATE_ZRLE_LEN);
            return true;
        }
        else
        {
            LV_LOG_ERROR("Unsupported encoding: %d\n", (int)m_encoding);
            finishConnection();
            return false;
        }
    }

    case STATE_RAW_DATA:
        return finishRawRect();

    case STATE_COPYRECT_DATA:
        return finishCopyRect();

    // --------------------------------------------------------
    // Tight Decoding Sub-states
    // --------------------------------------------------------
    case STATE_TIGHT_CTRL:
        return onTightCtrl();

    case STATE_TIGHT_FILL:
        return onTightFill();

    case STATE_TIGHT_FILTER:
        return onTightFilter();

    case STATE_TIGHT_PAL_COUNT:
        return onTightPalCount();

    case STATE_TIGHT_PAL_DATA:
        return onTightPalData();

    case STATE_TIGHT_VERBATIM_DATA:
        return tightRenderAndFinish();

    case STATE_TIGHT_DATA_CLEN:
        return onTightDataClen();

    case STATE_TIGHT_COMP_DATA:
        return onTightCompData();

    case STATE_TIGHT_JPEG_CLEN:
        return onTightJpegClen();

    case STATE_TIGHT_JPEG_DATA:
        return onTightJpegData();

    // --------------------------------------------------------
    // ZRLE Decoding Sub-states
    // --------------------------------------------------------
    case STATE_ZRLE_LEN:
    {
        m_zrleLen = read_be32(m_hdrBuf);
        if ((size_t)m_zrleLen > (size_t)rbuf_len)
        {
            LV_LOG_ERROR("ZRLE rect data too large: %u\n", (unsigned)m_zrleLen);
            finishConnection();
            return false;
        }

        if (m_zrleLen == 0)
            return finishZrleRect();

        expectBytes(rbuf_ptr, m_zrleLen, STATE_ZRLE_DATA);
        return true;
    }

    case STATE_ZRLE_DATA:
        return finishZrleRect();

    default:
        finishConnection();
        return false;
    }
}


// ============================================================
// Handshake Completion & Zlib Initialization
// ============================================================
bool VncClient::completeHandshake()
{
#if SUPPORT_SETPIXELFORMAT
    uint8_t spf[20];
    memset(spf, 0, sizeof(spf));
    spf[0] = 0;

    fmt.bpp         = 16;
    fmt.depth       = 16;
    fmt.big_endian  = 0;
    fmt.true_color  = 1;
    fmt.red_max     = 31;
    fmt.green_max   = 63;
    fmt.blue_max    = 31;
    fmt.red_shift   = 11;
    fmt.green_shift = 5;
    fmt.blue_shift  = 0;

    spf[4]  = fmt.bpp;
    spf[5]  = fmt.depth;
    spf[6]  = fmt.big_endian;
    spf[7]  = fmt.true_color;
    write_be16(&spf[8],  fmt.red_max);
    write_be16(&spf[10], fmt.green_max);
    write_be16(&spf[12], fmt.blue_max);
    spf[14] = fmt.red_shift;
    spf[15] = fmt.green_shift;
    spf[16] = fmt.blue_shift;

    if (!enqueueTx(spf, sizeof(spf)))
    {
        LV_LOG_ERROR("SetPixelFormat failed\n");
        failConnection(ERROR_HANDSHAKE_FAILED);
        return false;
    }
#endif

    const size_t pixels = (size_t)fbw * (size_t)fbh;
    if (pixels == 0 || pixels > 0x10000000u)
    {
        LV_LOG_ERROR("Framebuffer size invalid: %u x %u\n", (unsigned)fbw, (unsigned)fbh);
        failConnection(ERROR_HANDSHAKE_FAILED);
        return false;
    }

    bpp = fmt.bpp / 8;
    if (bpp < 1) bpp = 1;
    if (bpp > 4) bpp = 4;

    fb = (uint32_t*)VNC_MALLOC(pixels * sizeof(uint32_t));
    if (!fb)
    {
        LV_LOG_ERROR("Failed to allocate framebuffer\n");
        failConnection(ERROR_HANDSHAKE_FAILED);
        return false;
    }
    memset(fb, 0, pixels * sizeof(uint32_t));
    fb_pixels = pixels;

    size_t bufBytes = pixels * (size_t)bpp;
    rbuf_ptr = (uint8_t*)VNC_MALLOC(bufBytes);
    if (!rbuf_ptr)
    {
        LV_LOG_ERROR("Failed to allocate rbuf\n");
        failConnection(ERROR_HANDSHAKE_FAILED);
        return false;
    }
    rbuf_len = (uint32_t)bufBytes;

    temp_ptr = (uint8_t*)VNC_MALLOC(bufBytes);
    if (!temp_ptr)
    {
        LV_LOG_ERROR("Failed to allocate temp buffer\n");
        failConnection(ERROR_HANDSHAKE_FAILED);
        return false;
    }
    temp_len = (uint32_t)bufBytes;

    for (size_t i = 0; i < sizeof(m_zstrm) / sizeof(m_zstrm[0]); ++i)
    {
        memset(&m_zstrm[i], 0, sizeof(z_stream));
        m_zstrm[i].zalloc = Z_NULL;
        m_zstrm[i].zfree  = Z_NULL;
        m_zstrm[i].opaque = Z_NULL;
#if !USE_ZLIB
        m_zstrm[i].zalloc = custom_zalloc;
        m_zstrm[i].zfree  = custom_zfree;
#endif
        if (inflateInit(&m_zstrm[i]) != Z_OK)
        {
            for (size_t j = 0; j < i; ++j)
                inflateEnd(&m_zstrm[j]);
            LV_LOG_ERROR("inflateInit failed\n");
            failConnection(ERROR_HANDSHAKE_FAILED);
            return false;
        }
    }
    m_zstrmInit = true;

    m_started     = true;
    m_updateCount = 0;
    m_needUpdate  = false;
    m_fbuInFlight = 0;

    LV_LOG_INFO("Completed handshaking. Now start frame updating\n");
    notifyEvent(EVENT_CLIENT_STARTED, ERROR_NONE);

    if (!setEncodings())
    {
        finishConnection();
        return false;
    }

    if (!trySendUpdateRequest(true))
    {
        finishConnection();
        return false;
    }
#if APP_ENABLE_PERF_STATS
    m_fbuEndTicks = PerfStats::nowTicks();
#endif

    expectBytes(m_hdrBuf, 1, STATE_MSG_TYPE);
    return true;
}


// ============================================================
// VNC bit-reverse table & DES Challenge Auth
// ============================================================
static const unsigned char bit_rev[256] =
{
    0x00,0x80,0x40,0xC0,0x20,0xA0,0x60,0xE0,0x10,0x90,0x50,0xD0,0x30,0xB0,0x70,0xF0,
    0x08,0x88,0x48,0xC8,0x28,0xA8,0x68,0xE8,0x18,0x98,0x58,0xD8,0x38,0xB8,0x78,0xF8,
    0x04,0x84,0x44,0xC4,0x24,0xA4,0x64,0xE4,0x14,0x94,0x54,0xD4,0x34,0xB4,0x74,0xF4,
    0x0C,0x8C,0x4C,0xCC,0x2C,0xAC,0x6C,0xEC,0x1C,0x9C,0x5C,0xDC,0x3C,0xBC,0x7C,0xFC,
    0x02,0x82,0x42,0xC2,0x22,0xA2,0x62,0xE2,0x12,0x92,0x52,0xD2,0x32,0xB2,0x72,0xF2,
    0x0A,0x8A,0x4A,0xCA,0x2A,0xAA,0x6A,0xEA,0x1A,0x9A,0x5A,0xDA,0x3A,0xBA,0x7A,0xFA,
    0x06,0x86,0x46,0xC6,0x26,0xA6,0x66,0xE6,0x16,0x96,0x56,0xD6,0x36,0xB6,0x76,0xF6,
    0x0E,0x8E,0x4E,0xCE,0x2E,0xAE,0x6E,0xEE,0x1E,0x9E,0x5E,0xDE,0x3E,0xBE,0x7E,0xFE,
    0x01,0x81,0x41,0xC1,0x21,0xA1,0x61,0xE1,0x11,0x91,0x51,0xD1,0x31,0xB1,0x71,0xF1,
    0x09,0x89,0x49,0xC9,0x29,0xA9,0x69,0xE9,0x19,0x99,0x59,0xD9,0x39,0xB9,0x79,0xF9,
    0x05,0x85,0x45,0xC5,0x25,0xA5,0x65,0xE5,0x15,0x95,0x55,0xD5,0x35,0xB5,0x75,0xF5,
    0x0D,0x8D,0x4D,0xCD,0x2D,0xAD,0x6D,0xED,0x1D,0x9D,0x5D,0xDD,0x3D,0xBD,0x7D,0xFD,
    0x03,0x83,0x43,0xC3,0x23,0xA3,0x63,0xE3,0x13,0x93,0x53,0xD3,0x33,0xB3,0x73,0xF3,
    0x0B,0x8B,0x4B,0xCB,0x2B,0xAB,0x6B,0xEB,0x1B,0x9B,0x5B,0xDB,0x3B,0xBB,0x7B,0xFB,
    0x07,0x87,0x47,0xC7,0x27,0xA7,0x67,0xE7,0x17,0x97,0x57,0xD7,0x37,0xB7,0x77,0xF7,
    0x0F,0x8F,0x4F,0xCF,0x2F,0xAF,0x6F,0xEF,0x1F,0x9F,0x5F,0xDF,0x3F,0xBF,0x7F,0xFF
};

void VncClient::encryptChallenge(const uint8_t* challenge, const char* password, uint8_t* response)
{
    unsigned char key[8] = { 0 };
    size_t len = strlen(password);

    if (len > 8)
        len = 8;
    for (size_t i = 0; i < len; ++i)
        key[i] = bit_rev[(unsigned char)password[i]];

    rfbDesKey(key, EN0);
    rfbDes((unsigned char*)challenge, response);
    rfbDes((unsigned char*)(challenge + 8), response + 8);
}


// ============================================================
// Client-to-Server Messages
// ============================================================
bool VncClient::frameBufferUpdateRequest(bool full)
{
    uint8_t fb_req[10] = { 3, 1, 0, 0, 0, 0, 0, 0, 0, 0 };

    if (full)
        fb_req[1] = 0;

    fb_req[6] = (uint8_t)((fbw >> 8) & 0xFF);
    fb_req[7] = (uint8_t)(fbw & 0xFF);
    fb_req[8] = (uint8_t)((fbh >> 8) & 0xFF);
    fb_req[9] = (uint8_t)(fbh & 0xFF);

    if (enqueueTx(fb_req, sizeof(fb_req)))
    {
        return true;
    }

    LV_LOG_ERROR("Failed FramebufferUpdate request\n");
    return false;
}

bool VncClient::trySendUpdateRequest(bool full)
{
    if (!m_started || m_fbuInFlight > 0)
        return true;

    if (m_txLen > 0)
    {
        m_needUpdate = true;
        return true;
    }

    if (frameBufferUpdateRequest(full))
    {
        m_fbuInFlight++;
        m_updateCount++;
        m_needUpdate = false;
        return true;
    }

    return false;
}

bool VncClient::setEncodings()
{
    uint8_t setenc[4 + 4 * 4];
    size_t pos = 4;
    uint16_t count = 0;

#if VNC_ENCODING == USE_TIGHT_ENCODING
    write_be32(&setenc[pos], 7u);  pos += 4; count++; // Tight
#elif VNC_ENCODING == USE_ZRLE_ENCODING
    write_be32(&setenc[pos], 16u); pos += 4; count++; // ZRLE
#else
    write_be32(&setenc[pos], 0u);  pos += 4; count++; // Raw
#endif

    write_be32(&setenc[pos], 1u);  pos += 4; count++; // CopyRect

#if (VNC_ENCODING == USE_TIGHT_ENCODING) && ENABLE_JPEG_COMPRESSION
    // Tight JPEG quality pseudo-encoding (-32 + quality, range 0..9)
    write_be32(&setenc[pos], 0xFFFFFFE0u + (uint32_t)(VNC_JPEG_QUALITY & 0x0Fu));
    pos += 4; count++;
#endif

    // Compression level pseudo-encoding (-256 + level, range 0..9)
    write_be32(&setenc[pos], 0xFFFFFF00u + (uint32_t)(VNC_COMPRESSION_LEVEL & 0x0Fu));
    pos += 4; count++;

    setenc[0] = 2; // SetEncodings message type
    setenc[1] = 0; // padding
    write_be16(&setenc[2], count);

    if (enqueueTx(setenc, pos))
        return true;

    LV_LOG_ERROR("Failed to send SetEncodings\n");
    return false;
}


// ============================================================
// FramebufferUpdate & Decoders
// ============================================================
bool VncClient::getDirtyRect(uint16_t* x, uint16_t* y, uint16_t* w, uint16_t* h) const
{
    if (!m_dirtyValid)
        return false;

    if (x) *x = m_dirtyX1;
    if (y) *y = m_dirtyY1;
    if (w) *w = static_cast<uint16_t>(m_dirtyX2 - m_dirtyX1 + 1U);
    if (h) *h = static_cast<uint16_t>(m_dirtyY2 - m_dirtyY1 + 1U);
    return true;
}

void VncClient::markDirtyRect(uint16_t rx, uint16_t ry, uint16_t rw, uint16_t rh)
{
    if (rw == 0 || rh == 0)
        return;

    uint16_t x2 = static_cast<uint16_t>(rx + rw - 1U);
    uint16_t y2 = static_cast<uint16_t>(ry + rh - 1U);

    if (!m_dirtyValid)
    {
        m_dirtyValid = true;
        m_dirtyX1    = rx;
        m_dirtyY1    = ry;
        m_dirtyX2    = x2;
        m_dirtyY2    = y2;
    }
    else
    {
        if (rx < m_dirtyX1) m_dirtyX1 = rx;
        if (ry < m_dirtyY1) m_dirtyY1 = ry;
        if (x2 > m_dirtyX2) m_dirtyX2 = x2;
        if (y2 > m_dirtyY2) m_dirtyY2 = y2;
    }
}

bool VncClient::startNextRect()
{
    if (m_fbuRectsRemaining == 0)
    {
        if (m_updateCount <= 3)
        {
            uint16_t dx = 0, dy = 0, dw = 0, dh = 0;
            bool dirty = getDirtyRect(&dx, &dy, &dw, &dh);
            xil_printf("[VNC t=%ums] FBU done #%u: dirty=%d (%u,%u %ux%u)\r\n",
                       (unsigned)DisplayDriver::getTicksMs(),
                       (unsigned)m_updateCount,
                       dirty ? 1 : 0,
                       (unsigned)dx, (unsigned)dy, (unsigned)dw, (unsigned)dh);
        }
#if APP_ENABLE_PERF_STATS
        PerfStats::incVncUpdate();
        uint64_t endTicks = PerfStats::nowTicks();
        if (m_fbuStartTicks > 0 && endTicks >= m_fbuStartTicks)
            PerfStats::addFbuRxTicks(endTicks - m_fbuStartTicks);
        m_fbuStartTicks = 0;
        m_fbuEndTicks   = endTicks;
#endif
        if (m_cb.onFrameUpdate)
        {
#if APP_ENABLE_PERF_STATS
            uint64_t cbT0 = PerfStats::nowTicks();
            m_cb.onFrameUpdate(this, fb, fbw, fbh, m_cb.userData);
            PerfStats::addFrameCbTicks(PerfStats::nowTicks() - cbT0);
#else
            m_cb.onFrameUpdate(this, fb, fbw, fbh, m_cb.userData);
#endif
        }
        else
        {
            notifyEvent(EVENT_CLIENT_UPDATE_FRAME, ERROR_NONE);
        }

        if (m_fbuInFlight == 0)
        {
            if (!trySendUpdateRequest(false))
            {
                finishConnection();
                return false;
            }
        }

        expectBytes(m_hdrBuf, 1, STATE_MSG_TYPE);
        return true;
    }

    m_fbuRectsRemaining--;
    expectBytes(m_hdrBuf, 12, STATE_FBU_RECT_HDR);
    return true;
}

bool VncClient::checkRectangle(int rx, int ry, int rw, int rh)
{
    return rx >= 0 && ry >= 0 && rw > 0 && rh > 0 &&
           (size_t)rx + (size_t)rw <= (size_t)fbw &&
           (size_t)ry + (size_t)rh <= (size_t)fbh;
}

bool VncClient::finishRawRect()
{
#if APP_ENABLE_PERF_STATS
    uint64_t t0 = PerfStats::nowTicks();
    PerfStats::addVncRect(static_cast<uint32_t>(m_rw) * static_cast<uint32_t>(m_rh));
#endif
    const uint8_t* src = rbuf_ptr;
    const bool nativeXrgb = (bpp == 4 && !fmt.big_endian && fmt.true_color &&
                             fmt.red_max == 0xFF && fmt.green_max == 0xFF && fmt.blue_max == 0xFF &&
                             fmt.red_shift == 16 && fmt.green_shift == 8 && fmt.blue_shift == 0);

    if (nativeXrgb)
    {
        if (m_rx == 0 && m_rw == fbw)
        {
            memcpy(&fb[(size_t)m_ry * (size_t)fbw], src,
                   (size_t)m_rw * (size_t)m_rh * sizeof(uint32_t));
        }
        else
        {
            const size_t rowBytes = (size_t)m_rw * sizeof(uint32_t);
            uint32_t* dstRow = &fb[(size_t)m_ry * (size_t)fbw + (size_t)m_rx];
            for (int y = 0; y < (int)m_rh; ++y)
            {
                memcpy(dstRow, src, rowBytes);
                dstRow += fbw;
                src    += rowBytes;
            }
        }
    }
    else
    {
        uint32_t* dstRow = &fb[(size_t)m_ry * (size_t)fbw + (size_t)m_rx];
        for (int y = 0; y < (int)m_rh; ++y)
        {
            for (int x = 0; x < (int)m_rw; ++x)
            {
                dstRow[x] = pixel_to_32bit(src, &fmt);
                src += bpp;
            }
            dstRow += fbw;
        }
    }
#if APP_ENABLE_PERF_STATS
    PerfStats::addPixelDecodeTicks(PerfStats::nowTicks() - t0);
#endif
    markDirtyRect(m_rx, m_ry, m_rw, m_rh);

    return startNextRect();
}

bool VncClient::finishCopyRect()
{
    int src_x = (int)read_be16(m_hdrBuf + 0);
    int src_y = (int)read_be16(m_hdrBuf + 2);
    if (!checkRectangle(src_x, src_y, m_rw, m_rh))
    {
        LV_LOG_ERROR("CopyRect source out of bounds\n");
        finishConnection();
        return false;
    }

    if (src_y < (int)m_ry)
    {
        for (int y = (int)m_rh - 1; y >= 0; --y)
        {
            memmove(&fb[(size_t)(m_ry + y) * fbw + m_rx],
                    &fb[(size_t)(src_y + y) * fbw + src_x],
                    (size_t)m_rw * sizeof(uint32_t));
        }
    }
    else
    {
        for (int y = 0; y < (int)m_rh; ++y)
        {
            memmove(&fb[(size_t)(m_ry + y) * fbw + m_rx],
                    &fb[(size_t)(src_y + y) * fbw + src_x],
                    (size_t)m_rw * sizeof(uint32_t));
        }
    }

    markDirtyRect(m_rx, m_ry, m_rw, m_rh);
    return startNextRect();
}


// ============================================================
// Tight Encoding State Machine
// ============================================================
bool VncClient::onTightCtrl()
{
    freeTightBuffers();

    uint8_t ctrl = m_hdrBuf[0];
    m_tight.ctrl = ctrl;

    for (size_t i = 0; i < sizeof(m_zstrm) / sizeof(m_zstrm[0]); ++i)
    {
        if (ctrl & (1u << i))
            inflateReset(&m_zstrm[i]);
    }

    uint8_t ctype = (uint8_t)(ctrl >> 4);
    m_tight.ctype = ctype;

    size_t tpb = (fmt.bpp == 32 && fmt.depth == 24 &&
                  fmt.red_max == 0xFF && fmt.green_max == 0xFF && fmt.blue_max == 0xFF)
                 ? 3 : (size_t)(fmt.bpp / 8);
    m_tight.tpb = tpb;

    if (ctype == 0x08)
    {
        if (tpb == 0 || tpb > 4)
        {
            finishConnection();
            return false;
        }
        expectBytes(m_hdrBuf, tpb, STATE_TIGHT_FILL);
        return true;
    }

    if (ctype == 0x09)
    {
        m_tight.clen = 0;
        m_tight.clenStage = 0;
        expectBytes(m_hdrBuf, 1, STATE_TIGHT_JPEG_CLEN);
        return true;
    }

    int uncompressed = (ctype == 0x0A || ctype == 0x0E) ? 1 : 0;
    if (!uncompressed && ctype > 0x07)
    {
        LV_LOG_ERROR("Invalid Tight compression type %u\n", (unsigned)ctype);
        finishConnection();
        return false;
    }

    m_tight.uncompressed = uncompressed;
    m_tight.streamIdx    = (int)(ctype & 0x03);
    m_tight.filterId     = 0;
    m_tight.palSize      = 0;

    if (ctrl & 0x40)
    {
        expectBytes(m_hdrBuf, 1, STATE_TIGHT_FILTER);
        return true;
    }

    return tightAfterFilter();
}

bool VncClient::onTightFill()
{
#if APP_ENABLE_PERF_STATS
    uint64_t t0 = PerfStats::nowTicks();
    PerfStats::addVncRect(static_cast<uint32_t>(m_rw) * static_cast<uint32_t>(m_rh));
    PerfStats::incRectFill();
#endif
    uint32_t color = tight_pixel_to_32bit(m_hdrBuf, &fmt, m_tight.tpb);
    uint32_t* dstRow = &fb[(size_t)m_ry * (size_t)fbw + (size_t)m_rx];
    for (int y = 0; y < (int)m_rh; ++y)
    {
        for (int x = 0; x < (int)m_rw; ++x)
            dstRow[x] = color;
        dstRow += fbw;
    }
#if APP_ENABLE_PERF_STATS
    PerfStats::addPixelDecodeTicks(PerfStats::nowTicks() - t0);
#endif
    markDirtyRect(m_rx, m_ry, m_rw, m_rh);

    return startNextRect();
}

bool VncClient::onTightFilter()
{
    uint8_t f = m_hdrBuf[0];
    if (f > 2)
    {
        LV_LOG_ERROR("Unknown Tight filter id %u\n", (unsigned)f);
        finishConnection();
        return false;
    }
    m_tight.filterId = (int)f;
    return tightAfterFilter();
}

bool VncClient::tightAfterFilter()
{
    if (m_tight.filterId == 1)
    {
        expectBytes(m_hdrBuf, 1, STATE_TIGHT_PAL_COUNT);
        return true;
    }

    if (m_tight.filterId == 2 && m_tight.tpb != 3)
    {
        LV_LOG_ERROR("Tight gradient unsupported for %u bytes/pixel\n", (unsigned)m_tight.tpb);
        finishConnection();
        return false;
    }

    m_tight.bitsPixel = (m_tight.tpb == 3) ? 24 : (int)(m_tight.tpb * 8);
    return tightPrepareData();
}

bool VncClient::onTightPalCount()
{
    int palSize = (int)m_hdrBuf[0] + 1;
    if (palSize < 2 || palSize > 256 || m_tight.tpb > 4)
    {
        LV_LOG_ERROR("Invalid Tight palette size %d\n", palSize);
        finishConnection();
        return false;
    }

    m_tight.palSize = palSize;
    expectBytes(m_tight.palRawBuf, (size_t)palSize * m_tight.tpb, STATE_TIGHT_PAL_DATA);
    return true;
}

bool VncClient::onTightPalData()
{
    for (int i = 0; i < m_tight.palSize; ++i)
    {
        m_tight.palette[i] = tight_pixel_to_32bit(
            m_tight.palRawBuf + (size_t)i * m_tight.tpb,
            &fmt,
            m_tight.tpb);
    }
    m_tight.bitsPixel = (m_tight.palSize == 2) ? 1 : 8;
    return tightPrepareData();
}

bool VncClient::tightPrepareData()
{
    size_t rowSize = ((size_t)m_rw * (size_t)m_tight.bitsPixel + 7) / 8;
    size_t dataLen = rowSize * (size_t)m_rh;
    m_tight.dataLen = dataLen;

    if (dataLen <= (size_t)temp_len && temp_ptr != NULL)
    {
        m_tight.dataBuf   = temp_ptr;
        m_tight.dataOwned = false;
    }
    else
    {
        m_tight.dataBuf = (uint8_t*)VNC_MALLOC(dataLen ? dataLen : 1);
        if (!m_tight.dataBuf)
        {
            LV_LOG_ERROR("Tight data buffer alloc failed (%u bytes)\n", (unsigned)dataLen);
            finishConnection();
            return false;
        }
        m_tight.dataOwned = true;
    }

    if (!m_tight.uncompressed && dataLen < 12)
    {
        expectBytes(m_tight.dataBuf, dataLen, STATE_TIGHT_VERBATIM_DATA);
        return true;
    }

    m_tight.clen = 0;
    m_tight.clenStage = 0;
    expectBytes(m_hdrBuf, 1, STATE_TIGHT_DATA_CLEN);
    return true;
}

bool VncClient::onTightClenByte(uint8_t b, bool* done, size_t* outLen)
{
    if (m_tight.clenStage == 0)
    {
        m_tight.clen = (size_t)(b & 0x7F);
        if (b & 0x80)
        {
            m_tight.clenStage = 1;
            *done = false;
            return true;
        }
    }
    else if (m_tight.clenStage == 1)
    {
        m_tight.clen |= (size_t)(b & 0x7F) << 7;
        if (b & 0x80)
        {
            m_tight.clenStage = 2;
            *done = false;
            return true;
        }
    }
    else
    {
        m_tight.clen |= (size_t)b << 14;
    }

    *done = true;
    *outLen = m_tight.clen;
    return true;
}

bool VncClient::onTightDataClen()
{
    bool done = false;
    size_t zlen = 0;
    onTightClenByte(m_hdrBuf[0], &done, &zlen);

    if (!done)
    {
        expectBytes(m_hdrBuf, 1, STATE_TIGHT_DATA_CLEN);
        return true;
    }

    if (zlen == 0 || zlen > fb_pixels * 4 + 65536)
    {
        LV_LOG_ERROR("Tight bad data length %u\n", (unsigned)zlen);
        finishConnection();
        return false;
    }

    if (zlen <= (size_t)rbuf_len && rbuf_ptr != NULL)
    {
        m_tight.compBuf   = rbuf_ptr;
        m_tight.compOwned = false;
    }
    else
    {
        m_tight.compBuf = (uint8_t*)VNC_MALLOC(zlen);
        if (!m_tight.compBuf)
        {
            LV_LOG_ERROR("Tight comp buffer alloc failed (%u bytes)\n", (unsigned)zlen);
            finishConnection();
            return false;
        }
        m_tight.compOwned = true;
    }

    expectBytes(m_tight.compBuf, zlen, STATE_TIGHT_COMP_DATA);
    return true;
}

bool VncClient::onTightCompData()
{
    size_t zlen = m_tight.clen;
    bool ok = false;

    if (m_tight.uncompressed)
    {
        ok = (zlen == m_tight.dataLen);
        if (ok)
            memcpy(m_tight.dataBuf, m_tight.compBuf, m_tight.dataLen);
        else
            LV_LOG_ERROR("Tight length mismatch: %u != %u\n",
                         (unsigned)zlen, (unsigned)m_tight.dataLen);
    }
    else
    {
        z_stream* zs = &m_zstrm[m_tight.streamIdx];
#if APP_ENABLE_PERF_STATS
        uint64_t t0 = PerfStats::nowTicks();
        int zrc = zlib_inflate_exact(zs, m_tight.compBuf, zlen, m_tight.dataBuf, m_tight.dataLen);
        PerfStats::addInflateTicks(PerfStats::nowTicks() - t0);
#else
        int zrc = zlib_inflate_exact(zs, m_tight.compBuf, zlen, m_tight.dataBuf, m_tight.dataLen);
#endif
        ok = (zrc == Z_OK);
        if (!ok)
        {
            LV_LOG_ERROR(
                "Tight inflate failed (stream %d): zlib=%d msg=%s "
                "ctype=0x%02X filter=%d pal=%d rw=%u rh=%u tpb=%u "
                "zlen=%u data_len=%u left_in=%u left_out=%u\n",
                m_tight.streamIdx, zrc, zs->msg ? zs->msg : "-",
                (unsigned)m_tight.ctype, m_tight.filterId, m_tight.palSize,
                (unsigned)m_rw, (unsigned)m_rh, (unsigned)m_tight.tpb,
                (unsigned)zlen, (unsigned)m_tight.dataLen,
                (unsigned)zs->avail_in, (unsigned)zs->avail_out);
        }
    }

    if (m_tight.compBuf && m_tight.compOwned)
        VNC_FREE(m_tight.compBuf);
    m_tight.compBuf = NULL;
    m_tight.compOwned = false;

    if (!ok)
    {
        finishConnection();
        return false;
    }

    return tightRenderAndFinish();
}

bool VncClient::tightRenderAndFinish()
{
#if APP_ENABLE_PERF_STATS
    uint64_t t0 = PerfStats::nowTicks();
    PerfStats::addVncRect(static_cast<uint32_t>(m_rw) * static_cast<uint32_t>(m_rh));
    PerfStats::incRectZlib();
#endif
    switch (m_tight.filterId)
    {
    case 1:
        tight_render_palette(m_tight.dataBuf, m_tight.bitsPixel,
                             m_rw, m_rh, m_tight.palette, fb, fbw, m_rx, m_ry);
        break;
    case 2:
        tight_filter_gradient(m_tight.dataBuf, m_rw, m_rh, (int)m_tight.tpb);
        tight_render_pixels(m_tight.dataBuf, &fmt, m_tight.tpb,
                            m_rw, m_rh, fb, fbw, m_rx, m_ry);
        break;
    default:
        tight_render_pixels(m_tight.dataBuf, &fmt, m_tight.tpb,
                            m_rw, m_rh, fb, fbw, m_rx, m_ry);
        break;
    }
#if APP_ENABLE_PERF_STATS
    PerfStats::addPixelDecodeTicks(PerfStats::nowTicks() - t0);
#endif
    markDirtyRect(m_rx, m_ry, m_rw, m_rh);

    freeTightBuffers();
    return startNextRect();
}

bool VncClient::onTightJpegClen()
{
    bool done = false;
    size_t jpegLen = 0;
    onTightClenByte(m_hdrBuf[0], &done, &jpegLen);

    if (!done)
    {
        expectBytes(m_hdrBuf, 1, STATE_TIGHT_JPEG_CLEN);
        return true;
    }

    if (jpegLen == 0 || jpegLen > fb_pixels * 4 + 65536)
    {
        LV_LOG_ERROR("Tight JPEG bad length %u\n", (unsigned)jpegLen);
        finishConnection();
        return false;
    }

    if (jpegLen <= (size_t)rbuf_len && rbuf_ptr != NULL)
    {
        m_tight.compBuf   = rbuf_ptr;
        m_tight.compOwned = false;
    }
    else
    {
        m_tight.compBuf = (uint8_t*)VNC_MALLOC(jpegLen);
        if (!m_tight.compBuf)
        {
            LV_LOG_ERROR("Tight JPEG buffer alloc failed (%u bytes)\n", (unsigned)jpegLen);
            finishConnection();
            return false;
        }
        m_tight.compOwned = true;
    }

    expectBytes(m_tight.compBuf, jpegLen, STATE_TIGHT_JPEG_DATA);
    return true;
}

bool VncClient::onTightJpegData()
{
#if USE_JPEGLIB
    size_t jpegLen = m_tight.clen;
    uint8_t* jpegData = m_tight.compBuf;

    struct jpeg_decompress_struct cinfo;
    struct jpeg_error_mgr jerr;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, jpegData, (unsigned long)jpegLen);

    bool ok = true;
    if (jpeg_read_header(&cinfo, TRUE) == JPEG_HEADER_OK)
    {
        cinfo.out_color_space = JCS_EXT_BGRA;
        jpeg_start_decompress(&cinfo);
        if (cinfo.output_width > (JDIMENSION)m_rw || cinfo.output_height > (JDIMENSION)m_rh)
        {
            LV_LOG_ERROR("Tight JPEG size mismatch\n");
            jpeg_abort_decompress(&cinfo);
            ok = false;
        }
        else
        {
            for (int y = 0; y < (int)m_rh && y < (int)cinfo.output_height; ++y)
            {
                uint8_t* row = (uint8_t*)&fb[(size_t)(m_ry + y) * fbw + m_rx];
                jpeg_read_scanlines(&cinfo, &row, 1);
                for (int x = (int)cinfo.output_width; x < (int)m_rw; ++x)
                    fb[(size_t)(m_ry + y) * fbw + m_rx + x] = 0xFF000000u;
            }
            jpeg_finish_decompress(&cinfo);
        }
    }
    else
    {
        ok = false;
    }

    jpeg_destroy_decompress(&cinfo);
    freeTightBuffers();

    if (!ok)
    {
        finishConnection();
        return false;
    }

    markDirtyRect(m_rx, m_ry, m_rw, m_rh);
    return startNextRect();
#elif LV_USE_TJPGD
#if APP_ENABLE_PERF_STATS
    uint64_t t0 = PerfStats::nowTicks();
    PerfStats::addVncRect(static_cast<uint32_t>(m_rw) * static_cast<uint32_t>(m_rh));
    PerfStats::incRectJpeg();
#endif
    TjpgdMemCtx ctx;
    ctx.data = m_tight.compBuf;
    ctx.len  = m_tight.clen;
    ctx.pos  = 0;

    JDEC jd;
    JRESULT rc = jd_prepare(&jd, tjpgdInputCb, s_tjpgdPool, sizeof(s_tjpgdPool), &ctx);
    bool ok = false;
    if (rc == JDR_OK)
    {
        if (jd.width <= m_rw && jd.height <= m_rh)
        {
            rc = jd_decomp_xrgb8888(&jd, fb, fbw, m_rx, m_ry, m_rw, m_rh);
            ok = (rc == JDR_OK);
            if (!ok)
                xil_printf("[VNC] Tight JPEG jd_decomp_xrgb8888 failed: rc=%d\r\n", (int)rc);
        }
        else
        {
            xil_printf("[VNC] Tight JPEG size mismatch: %ux%u > %ux%u\r\n",
                       (unsigned)jd.width, (unsigned)jd.height,
                       (unsigned)m_rw, (unsigned)m_rh);
        }
    }
    else
    {
        xil_printf("[VNC] Tight JPEG jd_prepare failed: rc=%d len=%u\r\n",
                   (int)rc, (unsigned)m_tight.clen);
    }

#if APP_ENABLE_PERF_STATS
    PerfStats::addPixelDecodeTicks(PerfStats::nowTicks() - t0);
#endif
    freeTightBuffers();

    if (!ok)
    {
        finishConnection();
        return false;
    }

    markDirtyRect(m_rx, m_ry, m_rw, m_rh);
    return startNextRect();
#else
    LV_LOG_ERROR("Tight JPEG received but JPEG decoder is disabled\n");
    freeTightBuffers();
    finishConnection();
    return false;
#endif
}


// ============================================================
// ZRLE Decoder
// ============================================================
bool VncClient::finishZrleRect()
{
    size_t uncompSize = 0;
#if APP_ENABLE_PERF_STATS
    uint64_t t0 = PerfStats::nowTicks();
    bool zOk = zlib_decompress(&m_zstrm[0], rbuf_ptr, m_zrleLen, temp_ptr, temp_len, &uncompSize);
    uint64_t t1 = PerfStats::nowTicks();
    PerfStats::addInflateTicks(t1 - t0);
    if (!zOk)
#else
    if (!zlib_decompress(&m_zstrm[0], rbuf_ptr, m_zrleLen, temp_ptr, temp_len, &uncompSize))
#endif
    {
        LV_LOG_ERROR("ZRLE inflate failed\n");
        finishConnection();
        return false;
    }

#if APP_ENABLE_PERF_STATS
    PerfStats::addVncRect(static_cast<uint32_t>(m_rw) * static_cast<uint32_t>(m_rh));
    bool pOk = parse_zrle_buffer(temp_ptr, uncompSize, m_rx, m_ry, m_rw, m_rh, fb, fbw, &fmt);
    PerfStats::addPixelDecodeTicks(PerfStats::nowTicks() - t1);
    if (!pOk)
#else
    if (!parse_zrle_buffer(temp_ptr, uncompSize, m_rx, m_ry, m_rw, m_rh, fb, fbw, &fmt))
#endif
    {
        LV_LOG_ERROR("ZRLE tile decode failed\n");
        finishConnection();
        return false;
    }

    markDirtyRect(m_rx, m_ry, m_rw, m_rh);
    return startNextRect();
}


// ============================================================
// Zlib Decompress Helper
// ============================================================
bool VncClient::zlib_decompress(z_stream* zs, const uint8_t* in, size_t inlen,
                                uint8_t* out, size_t outlen, size_t* decompressed_size)
{
    if (inlen > (size_t)UINT_MAX || outlen > (size_t)UINT_MAX)
    {
        LV_LOG_ERROR("zlib_decompress error: out of range\n");
        return false;
    }

    zs->next_in   = (Bytef*)in;
    zs->avail_in  = (uInt)inlen;
    zs->next_out  = out;
    zs->avail_out = (uInt)outlen;

    while (zs->avail_in > 0)
    {
        uInt prev_avail_out = zs->avail_out;
        int ret = inflate(zs, Z_NO_FLUSH);

        if (ret == Z_NEED_DICT || ret == Z_DATA_ERROR || ret == Z_MEM_ERROR)
        {
            LV_LOG_ERROR("zlib_decompress error: %d\n", ret);
            return false;
        }

        if (ret == Z_STREAM_END)
            break;

        if (zs->avail_out == prev_avail_out)
        {
            LV_LOG_ERROR("zlib_decompress error: zs->avail_out == prev_avail_out\n");
            return false;
        }
    }

    if (decompressed_size != NULL)
        *decompressed_size = outlen - zs->avail_out;

    return true;
}
