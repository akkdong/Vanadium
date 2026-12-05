// ControlClient.h
// Winsock2 TCP client for communicating with Vanadium ControlServer.
//

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdint>
#include <string>
#include <vector>

#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

class ControlClient
{
public:
    static constexpr uint16_t kDefaultControlPort = 5999;
    static constexpr uint16_t kDefaultVncPort     = 5900;
    static constexpr uint32_t kDefaultTimeoutMs   = 5000;

public:
    ControlClient();
    ~ControlClient();

    ControlClient(const ControlClient&) = delete;
    ControlClient& operator=(const ControlClient&) = delete;

    // Initialize Winsock2 subsystem (reference-counted safely across calls).
    static bool initWinsock(std::string& errOut);
    static void cleanupWinsock();

    // Connect to the board's ControlServer and read the initial greeting banner.
    bool connectToDevice(const std::string& host,
                         uint16_t port,
                         uint32_t timeoutMs,
                         std::string& bannerOut,
                         std::string& errOut);

    // Gracefully close the TCP connection.
    void disconnect();

    bool isConnected() const { return m_sock != INVALID_SOCKET; }

    // Retrieve the local IPv4 address bound to the active control connection.
    bool getLocalIp(std::string& ipOut) const;

    // High-level ControlServer protocol commands
    bool authenticate(const std::string& pin, std::string& respOut, std::string& errOut);
    bool startVnc(const std::string& vncHost,
                  uint16_t vncPort,
                  const std::string& vncPassword,
                  std::string& respOut,
                  std::string& errOut);
    bool stopVnc(std::string& respOut, std::string& errOut);
    bool getStatus(std::string& respOut, std::string& errOut);
    bool captureFramebuffer(uint16_t& widthOut,
                            uint16_t& heightOut,
                            std::vector<uint8_t>& xrgbOut,
                            std::string& errOut);
    bool ping(std::string& respOut, std::string& errOut);
    bool help(std::string& respOut, std::string& errOut);
    bool quit(std::string& respOut, std::string& errOut);

    // Send a single line command (CRLF appended automatically) and read one response line.
    bool sendCommand(const std::string& command, std::string& respOut, std::string& errOut);

    // Helper to check whether a server response starts with "OK".
    static bool isOkResponse(const std::string& response);

private:
    bool sendAll(const char* data, size_t len, std::string& errOut);
    bool recvLine(std::string& lineOut, std::string& errOut);
    bool recvExactBytes(uint8_t* dst, size_t len, std::string& errOut);
    static std::string formatWsaError(int code);

private:
    SOCKET      m_sock;
    std::string m_rxBuffer;
};
