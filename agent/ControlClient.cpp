// ControlClient.cpp
// Winsock2 TCP client implementation for Vanadium ControlServer.
//

#include "ControlClient.h"

#include <cstdio>
#include <cstring>

namespace {

static int s_wsaRefCount = 0;

} // anonymous namespace

ControlClient::ControlClient()
    : m_sock(INVALID_SOCKET)
{
}

ControlClient::~ControlClient()
{
    disconnect();
}

bool ControlClient::initWinsock(std::string& errOut)
{
    if (s_wsaRefCount > 0)
    {
        ++s_wsaRefCount;
        return true;
    }

    WSADATA wsaData;
    int rc = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (rc != 0)
    {
        errOut = "WSAStartup failed: " + formatWsaError(rc);
        return false;
    }

    s_wsaRefCount = 1;
    return true;
}

void ControlClient::cleanupWinsock()
{
    if (s_wsaRefCount <= 0)
        return;

    --s_wsaRefCount;
    if (s_wsaRefCount == 0)
        WSACleanup();
}

std::string ControlClient::formatWsaError(int code)
{
    char buf[256] = {0};
    DWORD flags = FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD len = FormatMessageA(flags, nullptr, static_cast<DWORD>(code),
                               MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                               buf, static_cast<DWORD>(sizeof(buf) - 1), nullptr);
    while (len > 0 && (buf[len - 1] == '\r' || buf[len - 1] == '\n' || buf[len - 1] == ' '))
        buf[--len] = '\0';

    char out[320];
    if (len > 0)
        std::snprintf(out, sizeof(out), "%s (WSA %d)", buf, code);
    else
        std::snprintf(out, sizeof(out), "WSA error %d", code);
    return std::string(out);
}

bool ControlClient::connectToDevice(const std::string& host,
                                    uint16_t port,
                                    uint32_t timeoutMs,
                                    std::string& bannerOut,
                                    std::string& errOut)
{
    disconnect();
    bannerOut.clear();
    errOut.clear();

    if (host.empty() || port == 0)
    {
        errOut = "Invalid target host or port";
        return false;
    }

    char portStr[16];
    std::snprintf(portStr, sizeof(portStr), "%u", static_cast<unsigned>(port));

    addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    addrinfo* result = nullptr;
    int gaiErr = getaddrinfo(host.c_str(), portStr, &hints, &result);
    if (gaiErr != 0 || result == nullptr)
    {
        errOut = "Failed to resolve host '" + host + "': " + formatWsaError(gaiErr);
        return false;
    }

    SOCKET sock = INVALID_SOCKET;
    int lastErr = 0;

    for (addrinfo* ptr = result; ptr != nullptr; ptr = ptr->ai_next)
    {
        sock = socket(ptr->ai_family, ptr->ai_socktype, ptr->ai_protocol);
        if (sock == INVALID_SOCKET)
        {
            lastErr = WSAGetLastError();
            continue;
        }

        // Enable non-blocking mode temporarily for bounded connect timeout
        u_long nonBlocking = 1;
        ioctlsocket(sock, FIONBIO, &nonBlocking);

        int connRc = ::connect(sock, ptr->ai_addr, static_cast<int>(ptr->ai_addrlen));
        if (connRc == SOCKET_ERROR)
        {
            int wsaErr = WSAGetLastError();
            if (wsaErr != WSAEWOULDBLOCK && wsaErr != WSAEINPROGRESS)
            {
                lastErr = wsaErr;
                closesocket(sock);
                sock = INVALID_SOCKET;
                continue;
            }

            fd_set writeSet;
            fd_set exceptSet;
            FD_ZERO(&writeSet);
            FD_ZERO(&exceptSet);
            FD_SET(sock, &writeSet);
            FD_SET(sock, &exceptSet);

            timeval tv;
            tv.tv_sec  = static_cast<long>(timeoutMs / 1000U);
            tv.tv_usec = static_cast<long>((timeoutMs % 1000U) * 1000U);

            int selRc = select(0, nullptr, &writeSet, &exceptSet, &tv);
            if (selRc <= 0)
            {
                lastErr = (selRc == 0) ? WSAETIMEDOUT : WSAGetLastError();
                closesocket(sock);
                sock = INVALID_SOCKET;
                continue;
            }

            int soErr = 0;
            int soErrLen = sizeof(soErr);
            if (getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soErr), &soErrLen) == SOCKET_ERROR ||
                soErr != 0)
            {
                lastErr = (soErr != 0) ? soErr : WSAGetLastError();
                closesocket(sock);
                sock = INVALID_SOCKET;
                continue;
            }
        }

        // Restore blocking mode and apply send/receive timeouts and TCP_NODELAY
        u_long blocking = 0;
        ioctlsocket(sock, FIONBIO, &blocking);

        DWORD ioTimeout = static_cast<DWORD>(timeoutMs);
        setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&ioTimeout), sizeof(ioTimeout));
        setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ioTimeout), sizeof(ioTimeout));

        BOOL noDelay = TRUE;
        setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
        break;
    }

    freeaddrinfo(result);

    if (sock == INVALID_SOCKET)
    {
        errOut = "Failed to connect to " + host + ":" + portStr + " - " + formatWsaError(lastErr);
        return false;
    }

    m_sock = sock;
    m_rxBuffer.clear();

    // Read the server's initial greeting banner
    if (!recvLine(bannerOut, errOut))
    {
        disconnect();
        errOut = "Connected, but failed to read server banner: " + errOut;
        return false;
    }

    return true;
}

void ControlClient::disconnect()
{
    if (m_sock != INVALID_SOCKET)
    {
        shutdown(m_sock, SD_BOTH);
        closesocket(m_sock);
        m_sock = INVALID_SOCKET;
    }
    m_rxBuffer.clear();
}

bool ControlClient::getLocalIp(std::string& ipOut) const
{
    ipOut.clear();
    if (m_sock == INVALID_SOCKET)
        return false;

    sockaddr_in localAddr;
    int addrLen = sizeof(localAddr);
    if (getsockname(m_sock, reinterpret_cast<sockaddr*>(&localAddr), &addrLen) != 0)
        return false;

    char buf[64] = {0};
    if (!inet_ntop(AF_INET, &localAddr.sin_addr, buf, sizeof(buf)))
        return false;

    ipOut = buf;
    return true;
}

bool ControlClient::sendAll(const char* data, size_t len, std::string& errOut)
{
    if (m_sock == INVALID_SOCKET)
    {
        errOut = "Not connected";
        return false;
    }

    size_t sentTotal = 0;
    while (sentTotal < len)
    {
        int n = ::send(m_sock, data + sentTotal, static_cast<int>(len - sentTotal), 0);
        if (n == SOCKET_ERROR)
        {
            errOut = "send() failed: " + formatWsaError(WSAGetLastError());
            return false;
        }
        if (n == 0)
        {
            errOut = "Connection closed by peer during send";
            return false;
        }
        sentTotal += static_cast<size_t>(n);
    }
    return true;
}

bool ControlClient::recvLine(std::string& lineOut, std::string& errOut)
{
    if (m_sock == INVALID_SOCKET)
    {
        errOut = "Not connected";
        return false;
    }

    lineOut.clear();

    while (true)
    {
        size_t nlPos = m_rxBuffer.find('\n');
        if (nlPos != std::string::npos)
        {
            lineOut = m_rxBuffer.substr(0, nlPos);
            m_rxBuffer.erase(0, nlPos + 1);

            if (!lineOut.empty() && lineOut.back() == '\r')
                lineOut.pop_back();
            return true;
        }

        char chunk[512];
        int n = ::recv(m_sock, chunk, sizeof(chunk), 0);
        if (n == SOCKET_ERROR)
        {
            errOut = "recv() failed: " + formatWsaError(WSAGetLastError());
            return false;
        }
        if (n == 0)
        {
            if (!m_rxBuffer.empty())
            {
                lineOut = m_rxBuffer;
                m_rxBuffer.clear();
                if (!lineOut.empty() && lineOut.back() == '\r')
                    lineOut.pop_back();
                return true;
            }
            errOut = "Connection closed by server";
            return false;
        }

        m_rxBuffer.append(chunk, static_cast<size_t>(n));
        if (m_rxBuffer.size() > 8192)
        {
            errOut = "Server response exceeded maximum line length";
            return false;
        }
    }
}

bool ControlClient::recvExactBytes(uint8_t* dst, size_t len, std::string& errOut)
{
    if (m_sock == INVALID_SOCKET)
    {
        errOut = "Not connected";
        return false;
    }

    size_t received = 0;

    // Drain any bytes already buffered by recvLine() before issuing socket reads
    if (!m_rxBuffer.empty() && len > 0)
    {
        size_t take = (m_rxBuffer.size() < len) ? m_rxBuffer.size() : len;
        std::memcpy(dst, m_rxBuffer.data(), take);
        m_rxBuffer.erase(0, take);
        received += take;
    }

    while (received < len)
    {
        size_t remain = len - received;
        int req = (remain > 65536u) ? 65536 : static_cast<int>(remain);
        int n = ::recv(m_sock, reinterpret_cast<char*>(dst + received), req, 0);
        if (n == SOCKET_ERROR)
        {
            errOut = "recv() failed during binary transfer: " + formatWsaError(WSAGetLastError());
            return false;
        }
        if (n == 0)
        {
            errOut = "Connection closed by server during binary transfer (" +
                     std::to_string(received) + "/" + std::to_string(len) + " bytes)";
            return false;
        }
        received += static_cast<size_t>(n);
    }

    return true;
}

bool ControlClient::sendCommand(const std::string& command, std::string& respOut, std::string& errOut)
{
    respOut.clear();
    errOut.clear();

    std::string wire = command;
    while (!wire.empty() && (wire.back() == '\r' || wire.back() == '\n'))
        wire.pop_back();
    wire += "\r\n";

    if (!sendAll(wire.data(), wire.size(), errOut))
        return false;

    return recvLine(respOut, errOut);
}

bool ControlClient::authenticate(const std::string& pin, std::string& respOut, std::string& errOut)
{
    return sendCommand("AUTH " + pin, respOut, errOut);
}

bool ControlClient::startVnc(const std::string& vncHost,
                             uint16_t vncPort,
                             const std::string& vncPassword,
                             std::string& respOut,
                             std::string& errOut)
{
    char cmd[256];
    if (vncPassword.empty())
    {
        std::snprintf(cmd, sizeof(cmd), "CONNECT %s %u",
                      vncHost.c_str(), static_cast<unsigned>(vncPort));
    }
    else
    {
        std::snprintf(cmd, sizeof(cmd), "CONNECT %s %u %s",
                      vncHost.c_str(), static_cast<unsigned>(vncPort), vncPassword.c_str());
    }
    return sendCommand(cmd, respOut, errOut);
}

bool ControlClient::stopVnc(std::string& respOut, std::string& errOut)
{
    return sendCommand("STOP", respOut, errOut);
}

bool ControlClient::getStatus(std::string& respOut, std::string& errOut)
{
    return sendCommand("STATUS", respOut, errOut);
}

bool ControlClient::captureFramebuffer(uint16_t& widthOut,
                                       uint16_t& heightOut,
                                       std::vector<uint8_t>& xrgbOut,
                                       std::string& errOut)
{
    widthOut  = 0;
    heightOut = 0;
    xrgbOut.clear();
    errOut.clear();

    std::string header;
    if (!sendCommand("FRAMEBUFFER", header, errOut))
        return false;

    if (!isOkResponse(header))
    {
        errOut = header;
        return false;
    }

    unsigned w = 0, h = 0, byteCount = 0;
    char fmt[32] = {0};
    if (std::sscanf(header.c_str(), "OK FRAMEBUFFER %u %u %31s %u", &w, &h, fmt, &byteCount) != 4 ||
        w == 0 || h == 0 || w > 8192 || h > 8192)
    {
        errOut = "Unexpected framebuffer header: " + header;
        return false;
    }

    const size_t expectedBytes = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    if (static_cast<size_t>(byteCount) != expectedBytes)
    {
        errOut = "Framebuffer size mismatch in header (" + std::to_string(byteCount) +
                 " != " + std::to_string(expectedBytes) + ")";
        return false;
    }

    xrgbOut.resize(expectedBytes);
    if (!recvExactBytes(xrgbOut.data(), expectedBytes, errOut))
    {
        xrgbOut.clear();
        return false;
    }

    widthOut  = static_cast<uint16_t>(w);
    heightOut = static_cast<uint16_t>(h);
    return true;
}

bool ControlClient::ping(std::string& respOut, std::string& errOut)
{
    return sendCommand("PING", respOut, errOut);
}

bool ControlClient::help(std::string& respOut, std::string& errOut)
{
    return sendCommand("HELP", respOut, errOut);
}

bool ControlClient::quit(std::string& respOut, std::string& errOut)
{
    bool ok = sendCommand("QUIT", respOut, errOut);
    disconnect();
    return ok;
}

bool ControlClient::isOkResponse(const std::string& response)
{
    return response.size() >= 2 &&
           (response[0] == 'O' || response[0] == 'o') &&
           (response[1] == 'K' || response[1] == 'k') &&
           (response.size() == 2 || response[2] == ' ');
}
