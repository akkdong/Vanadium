// FastVncServer.h
// Lightweight RFB 3.8 (VNC) server powered by DxgiCapturer and Windows WIC JPEG encoder.
// Designed for ultra-low-latency streaming to Vanadium Zynq bare-metal VncClient.
//

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "DxgiCapturer.h"
#include "JpegEncoder.h"

struct FastVncServerConfig
{
    uint16_t   listenPort    = 5900;
    int        monitorIndex  = 0;
    CropConfig crop;
    uint16_t   maxWidth      = 1280;
    uint16_t   maxHeight     = 720;
    int        jpegQuality   = 78;     // 1..100 (0 = follow client Tight quality)
    bool       use420        = true;   // true = 4:2:0 (fastest TJpgDec), false = 4:2:2
    bool       forceRaw      = false;  // true = send lossless Raw rectangles instead of Tight JPEG
    bool       testPattern   = false;  // true = stream synthetic 60fps animated pattern (for benchmarking)
    uint32_t   maxFps        = 60;     // 0 = uncapped
};

class FastVncServer
{
public:
    FastVncServer();
    ~FastVncServer();

    FastVncServer(const FastVncServer&) = delete;
    FastVncServer& operator=(const FastVncServer&) = delete;

    // Bind listening TCP socket and initialize DXGI capturer + WIC JPEG encoder.
    bool start(const FastVncServerConfig& config, std::string& errOut);

    // Stop listening and release capture/encoder resources.
    void stop();

    // Run accept/serve loop until stopFlag becomes true.
    // If singleSession is true, returns after the first connected client disconnects.
    void run(std::atomic<bool>& stopFlag, bool singleSession);

    uint16_t getListenPort() const  { return m_actualPort; }
    uint16_t getFrameWidth() const  { return m_cfg.testPattern ? m_testW : m_capturer.getOutputWidth(); }
    uint16_t getFrameHeight() const { return m_cfg.testPattern ? m_testH : m_capturer.getOutputHeight(); }
    bool     isUsingDxgi() const    { return !m_cfg.testPattern && m_capturer.isUsingDxgi(); }

private:
    struct ClientPixelFormat
    {
        uint8_t  bpp         = 32;
        uint8_t  depth       = 24;
        uint8_t  bigEndian   = 0;
        uint8_t  trueColor   = 1;
        uint16_t redMax      = 255;
        uint16_t greenMax    = 255;
        uint16_t blueMax     = 255;
        uint8_t  redShift    = 16;
        uint8_t  greenShift  = 8;
        uint8_t  blueShift   = 0;
    };

    struct ClientSession
    {
        SOCKET            sock              = INVALID_SOCKET;
        ClientPixelFormat fmt;
        bool              supportsTight     = false;
        bool              supportsTightJpeg = false;
        int               clientJpegQuality = 78;
        bool              pendingReq        = false;
        bool              pendingFull       = false;
        std::string       peerAddr;
    };

private:
    bool serveClient(SOCKET clientSock, const std::string& peerAddr, std::atomic<bool>& stopFlag);
    bool performHandshake(ClientSession& sess, std::string& errOut);
    bool pollClientMessages(ClientSession& sess, uint32_t waitMs, bool& disconnected);
    bool readClientMessage(ClientSession& sess);
    bool sendFrameUpdate(ClientSession& sess,
                         const CapturedFrame& frame,
                         double& encodeMsOut,
                         double& sendMsOut,
                         size_t& wireBytesOut);

    static bool sendAll(SOCKET sock, const uint8_t* data, size_t len);
    static bool recvExact(SOCKET sock, uint8_t* dst, size_t len);
    static void appendBe16(std::vector<uint8_t>& buf, uint16_t v);
    static void appendBe32(std::vector<uint8_t>& buf, uint32_t v);
    static void appendTightCompactLen(std::vector<uint8_t>& buf, size_t len);

    void renderTestPattern(CapturedFrame& frameOut);

private:
    FastVncServerConfig  m_cfg;
    SOCKET               m_listenSock;
    uint16_t             m_actualPort;
    DxgiCapturer         m_capturer;
    JpegEncoder          m_jpeg;
    std::vector<uint8_t> m_jpegBuf;
    std::vector<uint8_t> m_sendBuf;
    uint16_t             m_testW;
    uint16_t             m_testH;
    uint32_t             m_testFrameIdx;
    std::vector<uint32_t> m_testBuf;
};
