// FastVncServer.cpp
// Lightweight RFB 3.8 server implementation powered by DXGI Desktop Duplication and WIC JPEG.
//

#include "FastVncServer.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>

namespace {

using SteadyClock = std::chrono::steady_clock;

static uint16_t readBe16(const uint8_t* p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

static uint32_t readBe32(const uint8_t* p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8)  |
           static_cast<uint32_t>(p[3]);
}

static int mapRfbQualityToPercent(int rfbQuality)
{
    static const int kTable[10] = { 25, 35, 45, 55, 62, 70, 76, 82, 88, 94 };
    if (rfbQuality < 0) rfbQuality = 0;
    if (rfbQuality > 9) rfbQuality = 9;
    return kTable[rfbQuality];
}

static std::string formatWsa(int code)
{
    char buf[256] = {0};
    DWORD len = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        static_cast<DWORD>(code),
        MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
        buf,
        static_cast<DWORD>(sizeof(buf) - 1),
        nullptr);
    while (len > 0 && (buf[len - 1] == '\r' || buf[len - 1] == '\n' || buf[len - 1] == ' '))
        buf[--len] = '\0';

    char out[320];
    if (len > 0)
        std::snprintf(out, sizeof(out), "%s (WSA %d)", buf, code);
    else
        std::snprintf(out, sizeof(out), "WSA error %d", code);
    return std::string(out);
}

} // anonymous namespace

FastVncServer::FastVncServer()
    : m_listenSock(INVALID_SOCKET)
    , m_actualPort(0)
    , m_testW(1280)
    , m_testH(720)
    , m_testFrameIdx(0)
{
}

FastVncServer::~FastVncServer()
{
    stop();
}

void FastVncServer::appendBe16(std::vector<uint8_t>& buf, uint16_t v)
{
    buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void FastVncServer::appendBe32(std::vector<uint8_t>& buf, uint32_t v)
{
    buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<uint8_t>((v >> 8)  & 0xFFu));
    buf.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void FastVncServer::appendTightCompactLen(std::vector<uint8_t>& buf, size_t len)
{
    uint8_t b0 = static_cast<uint8_t>(len & 0x7Fu);
    if (len > 0x7Fu)
    {
        b0 |= 0x80u;
        buf.push_back(b0);
        uint8_t b1 = static_cast<uint8_t>((len >> 7) & 0x7Fu);
        if (len > 0x3FFFu)
        {
            b1 |= 0x80u;
            buf.push_back(b1);
            buf.push_back(static_cast<uint8_t>((len >> 14) & 0xFFu));
        }
        else
        {
            buf.push_back(b1);
        }
    }
    else
    {
        buf.push_back(b0);
    }
}

bool FastVncServer::sendAll(SOCKET sock, const uint8_t* data, size_t len)
{
    size_t total = 0;
    while (total < len)
    {
        int n = ::send(sock,
                       reinterpret_cast<const char*>(data + total),
                       static_cast<int>(len - total),
                       0);
        if (n == SOCKET_ERROR || n == 0)
            return false;
        total += static_cast<size_t>(n);
    }
    return true;
}

bool FastVncServer::recvExact(SOCKET sock, uint8_t* dst, size_t len)
{
    size_t total = 0;
    while (total < len)
    {
        int n = ::recv(sock,
                       reinterpret_cast<char*>(dst + total),
                       static_cast<int>(len - total),
                       0);
        if (n == SOCKET_ERROR || n == 0)
            return false;
        total += static_cast<size_t>(n);
    }
    return true;
}

bool FastVncServer::start(const FastVncServerConfig& config, std::string& errOut)
{
    stop();
    m_cfg = config;

    if (m_cfg.testPattern)
    {
        m_testW = (m_cfg.maxWidth > 0) ? m_cfg.maxWidth : 1280;
        m_testH = (m_cfg.maxHeight > 0) ? m_cfg.maxHeight : 720;
        m_testFrameIdx = 0;
        m_testBuf.assign(static_cast<size_t>(m_testW) * m_testH, 0xFF000000u);
    }
    else
    {
        std::string capWarn;
        if (!m_capturer.init(m_cfg.monitorIndex, m_cfg.maxWidth, m_cfg.maxHeight, m_cfg.crop, capWarn))
        {
            errOut = capWarn;
            return false;
        }
        if (!capWarn.empty())
            std::cerr << "[Server] Warning: " << capWarn << "\n";
    }

    if (!m_cfg.forceRaw)
    {
        if (!m_jpeg.init(errOut))
        {
            m_capturer.shutdown();
            return false;
        }
    }

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
    {
        errOut = "socket() failed: " + formatWsa(WSAGetLastError());
        stop();
        return false;
    }

    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(m_cfg.listenPort);

    if (bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
    {
        errOut = "bind(port " + std::to_string(m_cfg.listenPort) + ") failed: " + formatWsa(WSAGetLastError());
        closesocket(s);
        stop();
        return false;
    }

    if (listen(s, 2) == SOCKET_ERROR)
    {
        errOut = "listen() failed: " + formatWsa(WSAGetLastError());
        closesocket(s);
        stop();
        return false;
    }

    sockaddr_in bound;
    int boundLen = sizeof(bound);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&bound), &boundLen) == 0)
        m_actualPort = ntohs(bound.sin_port);
    else
        m_actualPort = m_cfg.listenPort;

    m_listenSock = s;
    m_sendBuf.reserve(256 * 1024);
    m_jpegBuf.reserve(128 * 1024);

    if (m_cfg.testPattern)
    {
        std::cout << "[Server] Capture: Synthetic Test Pattern ("
                  << m_testW << "x" << m_testH << ")\n";
    }
    else
    {
        std::cout << "[Server] Capture: " << (m_capturer.isUsingDxgi() ? "DXGI Desktop Duplication" : "GDI Fallback")
                  << " monitor[" << m_cfg.monitorIndex << "] "
                  << m_capturer.getMonitorWidth() << "x" << m_capturer.getMonitorHeight();
        if (m_capturer.isCropped())
        {
            std::cout << " crop(" << m_capturer.getCropX() << "," << m_capturer.getCropY()
                      << " " << m_capturer.getSourceWidth() << "x" << m_capturer.getSourceHeight() << ")";
        }
        std::cout << " -> " << m_capturer.getOutputWidth() << "x" << m_capturer.getOutputHeight() << "\n";
    }
    std::cout << "[Server] Mode: "
              << (m_cfg.forceRaw ? "Raw (lossless)"
                                 : ("Tight + WIC JPEG (Q=" + std::to_string(m_cfg.jpegQuality) +
                                    (m_cfg.use420 ? ", 4:2:0)" : ", 4:2:2)")))
              << ", listening on TCP port " << m_actualPort << "\n";
    return true;
}

void FastVncServer::stop()
{
    if (m_listenSock != INVALID_SOCKET)
    {
        closesocket(m_listenSock);
        m_listenSock = INVALID_SOCKET;
    }
    m_actualPort = 0;
    m_jpeg.shutdown();
    m_capturer.shutdown();
}

void FastVncServer::run(std::atomic<bool>& stopFlag, bool singleSession)
{
    if (m_listenSock == INVALID_SOCKET)
        return;

    while (!stopFlag.load())
    {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(m_listenSock, &readSet);

        timeval tv;
        tv.tv_sec  = 0;
        tv.tv_usec = 100000; // 100 ms accept poll

        int rc = select(0, &readSet, nullptr, nullptr, &tv);
        if (rc <= 0)
            continue;

        sockaddr_in peer;
        int peerLen = sizeof(peer);
        SOCKET clientSock = accept(m_listenSock, reinterpret_cast<sockaddr*>(&peer), &peerLen);
        if (clientSock == INVALID_SOCKET)
            continue;

        char ipBuf[64] = {0};
        inet_ntop(AF_INET, &peer.sin_addr, ipBuf, sizeof(ipBuf));
        std::string peerStr = std::string(ipBuf) + ":" + std::to_string(ntohs(peer.sin_port));

        std::cout << "[Server] VNC client connected from " << peerStr << "\n";
        serveClient(clientSock, peerStr, stopFlag);
        std::cout << "[Server] VNC client disconnected (" << peerStr << ")\n";

        shutdown(clientSock, SD_BOTH);
        closesocket(clientSock);

        if (singleSession)
            break;
    }
}

bool FastVncServer::performHandshake(ClientSession& sess, std::string& errOut)
{
    // 1. RFB 3.8 ProtocolVersion
    const char* ver = "RFB 003.008\n";
    if (!sendAll(sess.sock, reinterpret_cast<const uint8_t*>(ver), 12))
    {
        errOut = "Failed sending RFB version";
        return false;
    }

    uint8_t clientVer[12];
    if (!recvExact(sess.sock, clientVer, 12) || std::memcmp(clientVer, "RFB ", 4) != 0)
    {
        errOut = "Invalid client RFB version";
        return false;
    }

    // 2. Security negotiation: Security Type 1 (None)
    const uint8_t secTypes[2] = { 1, 1 };
    if (!sendAll(sess.sock, secTypes, sizeof(secTypes)))
    {
        errOut = "Failed sending security types";
        return false;
    }

    uint8_t chosenSec = 0;
    if (!recvExact(sess.sock, &chosenSec, 1) || chosenSec != 1)
    {
        errOut = "Client selected unsupported security type";
        return false;
    }

    const uint8_t secOk[4] = { 0, 0, 0, 0 };
    if (!sendAll(sess.sock, secOk, sizeof(secOk)))
    {
        errOut = "Failed sending SecurityResult";
        return false;
    }

    // 3. ClientInit (1 byte shared-flag)
    uint8_t sharedFlag = 0;
    if (!recvExact(sess.sock, &sharedFlag, 1))
    {
        errOut = "Failed reading ClientInit";
        return false;
    }

    // 4. ServerInit (24 bytes + desktop name)
    const char* name = "Vanadium DXGI";
    const uint32_t nameLen = static_cast<uint32_t>(std::strlen(name));

    std::vector<uint8_t> initMsg;
    initMsg.reserve(24 + nameLen);
    appendBe16(initMsg, getFrameWidth());
    appendBe16(initMsg, getFrameHeight());

    // PixelFormat: 32bpp, 24-bit depth, little-endian XRGB8888 (matches Zynq VDMA natively)
    initMsg.push_back(32); // bits-per-pixel
    initMsg.push_back(24); // depth
    initMsg.push_back(0);  // big-endian-flag (little-endian)
    initMsg.push_back(1);  // true-color-flag
    appendBe16(initMsg, 255); // red-max
    appendBe16(initMsg, 255); // green-max
    appendBe16(initMsg, 255); // blue-max
    initMsg.push_back(16); // red-shift
    initMsg.push_back(8);  // green-shift
    initMsg.push_back(0);  // blue-shift
    initMsg.push_back(0);  // pad
    initMsg.push_back(0);  // pad
    initMsg.push_back(0);  // pad

    appendBe32(initMsg, nameLen);
    initMsg.insert(initMsg.end(), name, name + nameLen);

    if (!sendAll(sess.sock, initMsg.data(), initMsg.size()))
    {
        errOut = "Failed sending ServerInit";
        return false;
    }

    return true;
}

bool FastVncServer::readClientMessage(ClientSession& sess)
{
    uint8_t msgType = 0;
    if (!recvExact(sess.sock, &msgType, 1))
        return false;

    switch (msgType)
    {
    case 0: // SetPixelFormat (19 remaining bytes)
    {
        uint8_t buf[19];
        if (!recvExact(sess.sock, buf, sizeof(buf)))
            return false;
        sess.fmt.bpp        = buf[3];
        sess.fmt.depth      = buf[4];
        sess.fmt.bigEndian  = buf[5];
        sess.fmt.trueColor  = buf[6];
        sess.fmt.redMax     = readBe16(&buf[7]);
        sess.fmt.greenMax   = readBe16(&buf[9]);
        sess.fmt.blueMax    = readBe16(&buf[11]);
        sess.fmt.redShift   = buf[13];
        sess.fmt.greenShift = buf[14];
        sess.fmt.blueShift  = buf[15];
        return true;
    }

    case 2: // SetEncodings (3 + 4*count bytes)
    {
        uint8_t hdr[3];
        if (!recvExact(sess.sock, hdr, sizeof(hdr)))
            return false;
        uint16_t count = readBe16(&hdr[1]);
        sess.supportsTight     = false;
        sess.supportsTightJpeg = false;

        std::vector<uint8_t> encBuf(static_cast<size_t>(count) * 4u);
        if (count > 0 && !recvExact(sess.sock, encBuf.data(), encBuf.size()))
            return false;

        for (uint16_t i = 0; i < count; ++i)
        {
            int32_t enc = static_cast<int32_t>(readBe32(&encBuf[static_cast<size_t>(i) * 4u]));
            if (enc == 7)
                sess.supportsTight = true;
            else if (enc >= -32 && enc <= -23)
            {
                sess.supportsTightJpeg = true;
                sess.clientJpegQuality = mapRfbQualityToPercent(enc + 32);
            }
        }
        return true;
    }

    case 3: // FramebufferUpdateRequest (9 remaining bytes)
    {
        uint8_t req[9];
        if (!recvExact(sess.sock, req, sizeof(req)))
            return false;
        sess.pendingReq = true;
        if (req[0] == 0)
            sess.pendingFull = true;
        return true;
    }

    case 4: // KeyEvent (7 remaining bytes)
    {
        uint8_t dummy[7];
        return recvExact(sess.sock, dummy, sizeof(dummy));
    }

    case 5: // PointerEvent (5 remaining bytes)
    {
        uint8_t dummy[5];
        return recvExact(sess.sock, dummy, sizeof(dummy));
    }

    case 6: // ClientCutText (7 + len bytes)
    {
        uint8_t hdr[7];
        if (!recvExact(sess.sock, hdr, sizeof(hdr)))
            return false;
        uint32_t len = readBe32(&hdr[3]);
        if (len > (1u << 20))
            return false;
        std::vector<uint8_t> discard(len);
        if (len > 0 && !recvExact(sess.sock, discard.data(), len))
            return false;
        return true;
    }

    default:
        return false;
    }
}

bool FastVncServer::pollClientMessages(ClientSession& sess, uint32_t waitMs, bool& disconnected)
{
    disconnected = false;

    bool first = true;
    while (true)
    {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(sess.sock, &readSet);

        timeval tv;
        if (first && waitMs > 0)
        {
            tv.tv_sec  = static_cast<long>(waitMs / 1000u);
            tv.tv_usec = static_cast<long>((waitMs % 1000u) * 1000u);
        }
        else
        {
            tv.tv_sec  = 0;
            tv.tv_usec = 0;
        }
        first = false;

        int rc = select(0, &readSet, nullptr, nullptr, &tv);
        if (rc < 0)
        {
            disconnected = true;
            return false;
        }
        if (rc == 0)
            return true;

        if (!readClientMessage(sess))
        {
            disconnected = true;
            return false;
        }
    }
}

bool FastVncServer::sendFrameUpdate(ClientSession& sess,
                                    const CapturedFrame& frame,
                                    double& encodeMsOut,
                                    double& sendMsOut,
                                    size_t& wireBytesOut)
{
    encodeMsOut  = 0.0;
    sendMsOut    = 0.0;
    wireBytesOut = 0;

    const CaptureRect& r = frame.dirty;
    if (!frame.pixels || r.w == 0 || r.h == 0)
        return true;

    const bool useTightJpeg = !m_cfg.forceRaw && sess.supportsTight && sess.supportsTightJpeg;
    const auto tEncStart = SteadyClock::now();

    m_sendBuf.clear();
    // FramebufferUpdate header: type=0, pad=0, rectCount=1
    m_sendBuf.push_back(0);
    m_sendBuf.push_back(0);
    appendBe16(m_sendBuf, 1);

    if (useTightJpeg)
    {
        int quality = (m_cfg.jpegQuality > 0) ? m_cfg.jpegQuality : sess.clientJpegQuality;
        std::string jpegErr;
        if (!m_jpeg.encodeBgraRect(frame.pixels, frame.width,
                                   r.x, r.y, r.w, r.h,
                                   quality, m_cfg.use420,
                                   m_jpegBuf, jpegErr))
        {
            std::cerr << "[Server] WIC JPEG encode error: " << jpegErr << "\n";
            return false;
        }

        // Rectangle header (encoding = 7 Tight)
        appendBe16(m_sendBuf, r.x);
        appendBe16(m_sendBuf, r.y);
        appendBe16(m_sendBuf, r.w);
        appendBe16(m_sendBuf, r.h);
        appendBe32(m_sendBuf, 7u);

        // Tight JPEG sub-encoding: ctrl=0x90, compact length, raw Baseline JPEG bytes
        m_sendBuf.push_back(0x90u);
        appendTightCompactLen(m_sendBuf, m_jpegBuf.size());
        m_sendBuf.insert(m_sendBuf.end(), m_jpegBuf.begin(), m_jpegBuf.end());
    }
    else
    {
        // Lossless Raw rectangle (encoding = 0)
        appendBe16(m_sendBuf, r.x);
        appendBe16(m_sendBuf, r.y);
        appendBe16(m_sendBuf, r.w);
        appendBe16(m_sendBuf, r.h);
        appendBe32(m_sendBuf, 0u);

        if (sess.fmt.bpp == 16 && !sess.fmt.bigEndian && sess.fmt.redMax == 31 && sess.fmt.greenMax == 63)
        {
            const size_t rawBytes = static_cast<size_t>(r.w) * static_cast<size_t>(r.h) * 2u;
            const size_t base = m_sendBuf.size();
            m_sendBuf.resize(base + rawBytes);
            uint16_t* dst = reinterpret_cast<uint16_t*>(m_sendBuf.data() + base);
            for (uint16_t y = 0; y < r.h; ++y)
            {
                const uint32_t* srcRow = frame.pixels + static_cast<size_t>(r.y + y) * frame.width + r.x;
                for (uint16_t x = 0; x < r.w; ++x)
                {
                    uint32_t p = srcRow[x];
                    uint16_t r5 = static_cast<uint16_t>((p >> 19) & 0x1Fu);
                    uint16_t g6 = static_cast<uint16_t>((p >> 10) & 0x3Fu);
                    uint16_t b5 = static_cast<uint16_t>((p >> 3)  & 0x1Fu);
                    *dst++ = static_cast<uint16_t>((r5 << 11) | (g6 << 5) | b5);
                }
            }
        }
        else
        {
            // Native 32-bit little-endian XRGB8888 (direct memcpy path on Zynq)
            const size_t rowBytes = static_cast<size_t>(r.w) * sizeof(uint32_t);
            const size_t base = m_sendBuf.size();
            m_sendBuf.resize(base + rowBytes * static_cast<size_t>(r.h));
            uint8_t* dst = m_sendBuf.data() + base;
            for (uint16_t y = 0; y < r.h; ++y)
            {
                const uint32_t* srcRow = frame.pixels + static_cast<size_t>(r.y + y) * frame.width + r.x;
                std::memcpy(dst, srcRow, rowBytes);
                dst += rowBytes;
            }
        }
    }

    const auto tSendStart = SteadyClock::now();
    encodeMsOut = std::chrono::duration<double, std::milli>(tSendStart - tEncStart).count();

    bool ok = sendAll(sess.sock, m_sendBuf.data(), m_sendBuf.size());
    const auto tSendEnd = SteadyClock::now();
    sendMsOut    = std::chrono::duration<double, std::milli>(tSendEnd - tSendStart).count();
    wireBytesOut = m_sendBuf.size();
    return ok;
}

void FastVncServer::renderTestPattern(CapturedFrame& frameOut)
{
    const uint16_t w = m_testW;
    const uint16_t h = m_testH;
    const uint32_t shift = (m_testFrameIdx * 16u) % w;
    ++m_testFrameIdx;

    for (uint16_t y = 0; y < h; ++y)
    {
        uint32_t* row = m_testBuf.data() + static_cast<size_t>(y) * w;
        uint32_t g = (static_cast<uint32_t>(y) * 255u) / h;
        for (uint16_t x = 0; x < w; ++x)
        {
            uint32_t r = (((x + shift) % w) * 255u) / w;
            uint32_t b = 255u - r;
            row[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }

    frameOut.pixels  = m_testBuf.data();
    frameOut.width   = w;
    frameOut.height  = h;
    frameOut.changed = true;
    frameOut.dirty   = {0, 0, w, h};
}

bool FastVncServer::serveClient(SOCKET clientSock, const std::string& peerAddr, std::atomic<bool>& stopFlag)
{
    // Optimize TCP socket for low-latency streaming
    BOOL noDelay = TRUE;
    setsockopt(clientSock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));

    int sndBuf = 256 * 1024;
    setsockopt(clientSock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndBuf), sizeof(sndBuf));

    DWORD ioTimeout = 5000;
    setsockopt(clientSock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ioTimeout), sizeof(ioTimeout));
    setsockopt(clientSock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ioTimeout), sizeof(ioTimeout));

    ClientSession sess;
    sess.sock     = clientSock;
    sess.peerAddr = peerAddr;

    std::string hsErr;
    if (!performHandshake(sess, hsErr))
    {
        std::cerr << "[Server] Handshake failed: " << hsErr << "\n";
        return false;
    }

    // Performance reporting window (2 seconds)
    auto     winStart       = SteadyClock::now();
    auto     lastFrameTime  = winStart;
    uint32_t winFrames      = 0;
    uint64_t winBytes       = 0;
    uint64_t winDirtyPixels = 0;
    double   winCapMs       = 0.0;
    double   winEncMs       = 0.0;
    double   winSendMs      = 0.0;

    const double minFrameIntervalMs = (m_cfg.maxFps > 0) ? (1000.0 / static_cast<double>(m_cfg.maxFps)) : 0.0;

    while (!stopFlag.load())
    {
        bool disconnected = false;
        // Wait up to 20ms for client FBU request if none is pending; otherwise drain non-blocking
        uint32_t pollWaitMs = sess.pendingReq ? 0u : 20u;
        if (!pollClientMessages(sess, pollWaitMs, disconnected) || disconnected)
            break;

        if (!sess.pendingReq)
            continue;

        // Optional FPS pacing
        if (minFrameIntervalMs > 0.0)
        {
            double sinceLastMs = std::chrono::duration<double, std::milli>(SteadyClock::now() - lastFrameTime).count();
            if (sinceLastMs < minFrameIntervalMs)
            {
                DWORD sleepMs = static_cast<DWORD>(minFrameIntervalMs - sinceLastMs);
                if (sleepMs > 0)
                    Sleep(sleepMs);
            }
        }

        // Capture next frame (synthetic test pattern or live DXGI desktop)
        const auto tCapStart = SteadyClock::now();
        CapturedFrame frame;
        if (m_cfg.testPattern)
        {
            renderTestPattern(frame);
        }
        else
        {
            std::string capErr;
            if (!m_capturer.captureFrame(16, sess.pendingFull, frame, capErr))
            {
                std::cerr << "[Server] Capture error: " << capErr << "\n";
                Sleep(50);
                continue;
            }
        }
        const double capMs = std::chrono::duration<double, std::milli>(SteadyClock::now() - tCapStart).count();

        if (!frame.changed)
            continue;

        // Consume pending FBU request and transmit atomic frame update
        sess.pendingReq  = false;
        sess.pendingFull = false;

        double encMs = 0.0;
        double sendMs = 0.0;
        size_t wireBytes = 0;
        if (!sendFrameUpdate(sess, frame, encMs, sendMs, wireBytes))
            break;

        lastFrameTime = SteadyClock::now();
        winFrames++;
        winBytes       += wireBytes;
        winDirtyPixels += static_cast<uint64_t>(frame.dirty.w) * static_cast<uint64_t>(frame.dirty.h);
        winCapMs       += capMs;
        winEncMs       += encMs;
        winSendMs      += sendMs;

        double winElapsedMs = std::chrono::duration<double, std::milli>(lastFrameTime - winStart).count();
        if (winElapsedMs >= 2000.0)
        {
            double fps       = (winFrames * 1000.0) / winElapsedMs;
            double kbps      = (static_cast<double>(winBytes) * 1000.0) / (winElapsedMs * 1024.0);
            double kbPerF    = (winFrames > 0) ? (static_cast<double>(winBytes) / (winFrames * 1024.0)) : 0.0;
            double fullPx    = static_cast<double>(frame.width) * static_cast<double>(frame.height) * winFrames;
            double areaPct   = (fullPx > 0.0) ? ((static_cast<double>(winDirtyPixels) * 100.0) / fullPx) : 0.0;

            std::printf("[Server %.0fms] %.1f fps (%u frames, %.0f%% area, %.1f KB/f, %.0f KB/s) | "
                        "avg ms: cap=%.1f enc=%.1f send=%.1f\n",
                        winElapsedMs, fps, winFrames, areaPct, kbPerF, kbps,
                        winCapMs / winFrames, winEncMs / winFrames, winSendMs / winFrames);
            std::fflush(stdout);

            winStart       = lastFrameTime;
            winFrames      = 0;
            winBytes       = 0;
            winDirtyPixels = 0;
            winCapMs       = 0.0;
            winEncMs       = 0.0;
            winSendMs      = 0.0;
        }
    }

    return true;
}
