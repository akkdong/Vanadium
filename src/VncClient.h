// VncClient.h (lwIP Raw API bare-metal port, no SDL/OS dependency)
//

#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "lwip/tcp.h"
#include "lwip/ip_addr.h"
#include "lwip/pbuf.h"
#include "lwip/err.h"
#include "lwip/def.h"

#include "lvgl.h"
#include "vncDefines.h"
#include "zlib_inflate.h"


// ============================================================
// Bare-metal / lwIP Raw API Configuration Macros
// ============================================================

// Non-blocking TX staging buffer size in bytes
#ifndef VNC_LWIP_TX_BUF_SIZE
#define VNC_LWIP_TX_BUF_SIZE        256
#endif

// tcp_poll interval in coarse TCP timer ticks (~500ms per tick; 2 ~= 1s)
#ifndef VNC_LWIP_POLL_INTERVAL
#define VNC_LWIP_POLL_INTERVAL      2
#endif

// Connect/handshake timeout in tcp_poll callbacks (0 = disabled)
#ifndef VNC_LWIP_CONNECT_TIMEOUT
#define VNC_LWIP_CONNECT_TIMEOUT    15
#endif

// Customizable heap allocator for bare-metal (override to place large buffers in SDRAM/PSRAM)
#ifndef VNC_MALLOC
#define VNC_MALLOC(sz)              lv_malloc(sz)
#endif

#ifndef VNC_FREE
#define VNC_FREE(ptr)               lv_free(ptr)
#endif


//
//
//

class VncClient
{
public:
    enum EventType_e
    {
        EVENT_CLIENT_STARTED,
        EVENT_CLIENT_UPDATE_FRAME,
        EVENT_CLIENT_FINISHED,
        EVENT_CLIENT_FAILED,
    };

    enum Error_e
    {
        ERROR_NONE,
        ERROR_SOCKET_FAILED,
        ERROR_CONNECT_FAILED,
        ERROR_HANDSHAKE_FAILED,
    };

    enum ClientState_e
    {
        STATE_IDLE = 0,
        STATE_DNS_RESOLVING,
        STATE_CONNECTING,

        // RFB 3.8 Handshake
        STATE_HS_VERSION,
        STATE_HS_SEC_COUNT,
        STATE_HS_SEC_TYPES,
        STATE_HS_AUTH_CHALLENGE,
        STATE_HS_SEC_RESULT,
        STATE_HS_SERVER_INIT,
        STATE_HS_DESKTOP_NAME,

        // Main Server-to-Client Message Loop
        STATE_MSG_TYPE,

        // FramebufferUpdate
        STATE_FBU_HEADER,
        STATE_FBU_RECT_HDR,
        STATE_RAW_DATA,
        STATE_COPYRECT_DATA,

        // Tight decoding
        STATE_TIGHT_CTRL,
        STATE_TIGHT_FILL,
        STATE_TIGHT_FILTER,
        STATE_TIGHT_PAL_COUNT,
        STATE_TIGHT_PAL_DATA,
        STATE_TIGHT_VERBATIM_DATA,
        STATE_TIGHT_DATA_CLEN,
        STATE_TIGHT_COMP_DATA,
        STATE_TIGHT_JPEG_CLEN,
        STATE_TIGHT_JPEG_DATA,

        // ZRLE decoding
        STATE_ZRLE_LEN,
        STATE_ZRLE_DATA,

        // Other server messages
        STATE_CMAP_HEADER,
        STATE_CMAP_DATA,
        STATE_CUTTEXT_HEADER,
        STATE_CUTTEXT_DATA,

        STATE_CLOSED,
    };

    // Bare-metal callback interface (replaces SDL/VncApplication event coupling)
    struct Callbacks
    {
        void (*onEvent)(VncClient* client, EventType_e event, Error_e error, void* userData);
        void (*onFrameUpdate)(VncClient* client, const uint32_t* fb, uint16_t width, uint16_t height, void* userData);
        void* userData;
    };

public:
    explicit VncClient(const Callbacks* callbacks = NULL);
    ~VncClient();

    void setCallbacks(const Callbacks* callbacks);

    bool connectToServer(const char* addr, unsigned short port, const char* pass);
    void disconnect();
    void reset();

    // Call periodically in the bare-metal main loop (alongside ethernetif_input / sys_check_timeouts)
    // to flush queued TX data or pending FramebufferUpdate requests without waiting for tcp_poll.
    void poll();

    // Status & framebuffer accessors
    ClientState_e   getState() const            { return m_state; }
    Error_e         getLastError() const        { return (Error_e)m_errno; }
    bool            isConnected() const         { return m_pcb != NULL && m_started; }
    uint16_t        getWidth() const            { return fbw; }
    uint16_t        getHeight() const           { return fbh; }
    int             getBpp() const              { return bpp; }
    const uint32_t* getFrameBuffer() const      { return fb; }
    size_t          getFrameBufferSize() const  { return fb_pixels * sizeof(uint32_t); }

    // Retrieve dirty bounding box of the most recently completed FramebufferUpdate
    bool            getDirtyRect(uint16_t* x, uint16_t* y, uint16_t* w, uint16_t* h) const;

protected:
    // lwIP Raw API callbacks
    static err_t tcpConnectedCallback(void* arg, struct tcp_pcb* tpcb, err_t err);
    static err_t tcpRecvCallback(void* arg, struct tcp_pcb* tpcb, struct pbuf* p, err_t err);
    static err_t tcpSentCallback(void* arg, struct tcp_pcb* tpcb, u16_t len);
    static err_t tcpPollCallback(void* arg, struct tcp_pcb* tpcb);
    static void  tcpErrCallback(void* arg, err_t err);
#if LWIP_DNS
    static void  dnsFoundCallback(const char* name, const ip_addr_t* ipaddr, void* arg);
#endif

    err_t onConnected(struct tcp_pcb* tpcb, err_t err);
    err_t onRecv(struct tcp_pcb* tpcb, struct pbuf* p, err_t err);
    err_t onSent(struct tcp_pcb* tpcb, u16_t len);
    err_t onPoll(struct tcp_pcb* tpcb);
    void  onErr(err_t err);

    void cleanup();

private:
    bool startTcpConnect(const ip_addr_t* ipaddr);
    bool closePcb(bool abortPcb);
    bool failConnection(Error_e errCode);
    bool finishConnection();
    void notifyEvent(EventType_e event, Error_e error);

    // Non-blocking TX helpers
    bool enqueueTx(const uint8_t* data, size_t len);
    bool flushTx();

    // Streaming RX expectation & state machine
    void expectBytes(uint8_t* dst, size_t len, ClientState_e nextState);
    bool feedData(const uint8_t* data, size_t len);
    bool onStateDataReady();

    // Handshake helpers
    bool completeHandshake();
    void encryptChallenge(const uint8_t* challenge, const char* password, uint8_t* response);

    // Client-to-server messages
    bool frameBufferUpdateRequest(bool full);
    bool trySendUpdateRequest(bool full);
    bool setEncodings();

    // FramebufferUpdate & rectangle decoding helpers
    bool startNextRect();
    bool checkRectangle(int rx, int ry, int rw, int rh);
    void markDirtyRect(uint16_t rx, uint16_t ry, uint16_t rw, uint16_t rh);
    bool finishRawRect();
    bool finishCopyRect();
    bool finishZrleRect();

    // Tight decoding sub-steps
    bool onTightCtrl();
    bool onTightFill();
    bool onTightFilter();
    bool tightAfterFilter();
    bool onTightPalCount();
    bool onTightPalData();
    bool tightPrepareData();
    bool onTightClenByte(uint8_t b, bool* done, size_t* outLen);
    bool onTightDataClen();
    bool onTightCompData();
    bool tightRenderAndFinish();
    bool onTightJpegClen();
    bool onTightJpegData();
    void freeTightBuffers();

    // Zlib helper
    bool zlib_decompress(z_stream* zs, const uint8_t* in, size_t inlen,
                         uint8_t* out, size_t outlen, size_t* decompressed_size);

private:
    struct TightContext
    {
        uint8_t  ctrl;
        uint8_t  ctype;
        int      streamIdx;
        int      filterId;
        int      uncompressed;
        int      bitsPixel;
        int      palSize;
        size_t   tpb;
        size_t   dataLen;
        size_t   clen;
        uint8_t  clenStage;

        uint32_t palette[256];
        uint8_t  palRawBuf[256 * 4];

        uint8_t* dataBuf;
        bool     dataOwned;
        uint8_t* compBuf;
        bool     compOwned;
    };

private:
    Callbacks m_cb;

    char m_addr[64];
    unsigned short m_port;
    char m_pass[64];

    // lwIP TCP control block
    struct tcp_pcb* m_pcb;
    bool m_pcbAborted;

    // Connection / protocol state
    ClientState_e m_state;
    bool m_started;
    bool m_eventSent;
    bool m_needUpdate;
    uint8_t m_fbuInFlight;
    int  m_errno;
    uint32_t m_updateCount;
    uint32_t m_pollTicks;

    // Non-blocking TX queue
    uint8_t m_txBuf[VNC_LWIP_TX_BUF_SIZE];
    size_t  m_txHead;
    size_t  m_txLen;

    // Streaming RX accumulation state
    uint8_t* m_rxDst;
    size_t   m_rxExpected;
    size_t   m_rxReceived;
    uint8_t  m_hdrBuf[256];

    // Handshake temporary state
    uint8_t  m_nsec;
    uint32_t m_nameLen;
    char*    m_nameBuf;

    // Framebuffer & pixel format
    int bpp;
    uint16_t fbw, fbh;
    PixelFormat fmt;
    uint32_t* fb;
    size_t fb_pixels;

    // Reusable decode buffers
    uint8_t* rbuf_ptr;
    uint32_t rbuf_len;
    uint8_t* temp_ptr;
    uint32_t temp_len;

    // Current FramebufferUpdate / rectangle state
    uint16_t m_fbuRectsRemaining;
    uint16_t m_rx, m_ry, m_rw, m_rh;
    int32_t  m_encoding;
    uint32_t m_zrleLen;
    TightContext m_tight;

    // Dirty bounding box accumulated across rectangles in current FramebufferUpdate
    bool     m_dirtyValid;
    uint16_t m_dirtyX1, m_dirtyY1, m_dirtyX2, m_dirtyY2;

    // Timing markers for FramebufferUpdate wait vs transfer diagnostics
    uint64_t m_fbuEndTicks;
    uint64_t m_fbuStartTicks;

    // Zlib streams (Tight uses up to 4 streams, ZRLE uses stream 0)
    z_stream m_zstrm[4];
    bool m_zstrmInit;
};
