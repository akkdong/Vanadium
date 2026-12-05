// main.cpp
// Command-line, interactive control agent, and DXGI Desktop Duplication VNC server
// for Vanadium Network Display.
//

#include "ControlClient.h"
#include "FastVncServer.h"
#include "ImageWriter.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <string>
#include <vector>

namespace {

static std::atomic<bool> g_stopRequested(false);

static BOOL WINAPI consoleCtrlHandler(DWORD ctrlType)
{
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT)
    {
        g_stopRequested.store(true);
        return TRUE;
    }
    return FALSE;
}

static std::string toLowerCopy(const std::string& s)
{
    std::string out = s;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

static bool parsePort(const std::string& s, uint16_t& portOut, bool allowZero = false)
{
    if (s.empty())
        return false;

    char* endPtr = nullptr;
    long val = std::strtol(s.c_str(), &endPtr, 10);
    if (!endPtr || *endPtr != '\0' || val < (allowZero ? 0 : 1) || val > 65535)
        return false;

    portOut = static_cast<uint16_t>(val);
    return true;
}

static bool parseSize(const std::string& s, uint16_t& wOut, uint16_t& hOut)
{
    size_t xPos = s.find_first_of("xX");
    if (xPos == std::string::npos)
        return false;

    char* end1 = nullptr;
    char* end2 = nullptr;
    long w = std::strtol(s.substr(0, xPos).c_str(), &end1, 10);
    long h = std::strtol(s.substr(xPos + 1).c_str(), &end2, 10);
    if (!end1 || *end1 != '\0' || !end2 || *end2 != '\0')
        return false;
    if (w < 0 || h < 0 || w > 16384 || h > 16384)
        return false;

    wOut = static_cast<uint16_t>(w);
    hOut = static_cast<uint16_t>(h);
    return true;
}

static bool parseCrop(const std::string& s, CropConfig& cropOut)
{
    cropOut = CropConfig{};
    if (s.empty())
        return false;

    std::string lower = toLowerCopy(s);
    if (lower == "center")
    {
        cropOut.enabled = true;
        cropOut.center  = true;
        return true;
    }

    // Split on ':' or ',' (':' avoids quoting issues in PowerShell)
    std::vector<long> parts;
    size_t pos = 0;
    while (pos <= s.size())
    {
        size_t sep = s.find_first_of(":,", pos);
        std::string token = (sep == std::string::npos) ? s.substr(pos) : s.substr(pos, sep - pos);
        if (token.empty())
            return false;

        char* endPtr = nullptr;
        long val = std::strtol(token.c_str(), &endPtr, 10);
        if (!endPtr || *endPtr != '\0' || val < 0 || val > 16384)
            return false;
        parts.push_back(val);

        if (sep == std::string::npos)
            break;
        pos = sep + 1;
    }

    if (parts.size() != 2 && parts.size() != 4)
        return false;

    cropOut.enabled = true;
    cropOut.center  = false;
    cropOut.x       = static_cast<uint16_t>(parts[0]);
    cropOut.y       = static_cast<uint16_t>(parts[1]);
    if (parts.size() == 4)
    {
        if (parts[2] < 16 || parts[3] < 16)
            return false;
        cropOut.w = static_cast<uint16_t>(parts[2]);
        cropOut.h = static_cast<uint16_t>(parts[3]);
    }
    return true;
}

static std::string makeDefaultCaptureFilename()
{
    std::time_t now = std::time(nullptr);
    std::tm tmBuf;
    localtime_s(&tmBuf, &now);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "vanadium_fb_%04d%02d%02d_%02d%02d%02d.png",
                  tmBuf.tm_year + 1900, tmBuf.tm_mon + 1, tmBuf.tm_mday,
                  tmBuf.tm_hour, tmBuf.tm_min, tmBuf.tm_sec);
    return std::string(buf);
}

static bool performFramebufferCapture(ControlClient& client,
                                      const std::string& outPathArg,
                                      std::string& errOut)
{
    std::string outPath = outPathArg.empty() ? makeDefaultCaptureFilename() : outPathArg;
    uint16_t w = 0, h = 0;
    std::vector<uint8_t> raw;

    const auto t0 = std::chrono::steady_clock::now();
    if (!client.captureFramebuffer(w, h, raw, errOut))
        return false;
    const auto t1 = std::chrono::steady_clock::now();

    if (!ImageWriter::saveXrgb8888(outPath,
                                   reinterpret_cast<const uint32_t*>(raw.data()),
                                   w, h, errOut))
    {
        return false;
    }
    const auto t2 = std::chrono::steady_clock::now();

    double rxMs   = std::chrono::duration<double, std::milli>(t1 - t0).count();
    double saveMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    std::printf("< OK Saved framebuffer (%ux%u, %zu bytes) to '%s' (rx=%.1f ms, save=%.1f ms)\n",
                static_cast<unsigned>(w), static_cast<unsigned>(h),
                raw.size(), outPath.c_str(), rxMs, saveMs);
    return true;
}

static int printMonitorList()
{
    std::vector<MonitorInfo> monitors;
    std::string err;
    if (!DxgiCapturer::enumerateMonitors(monitors, err))
    {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    std::cout << "Detected display monitors (" << monitors.size() << "):\n";
    for (const MonitorInfo& m : monitors)
    {
        std::cout << "  [" << m.index << "] "
                  << m.width << "x" << m.height
                  << "  pos=(" << m.left << "," << m.top << ")";
        if (m.isPrimary)
            std::cout << "  [Primary]";
        if (!m.deviceName.empty())
            std::cout << "  " << m.deviceName;
        if (!m.adapterName.empty())
            std::cout << "  (" << m.adapterName << ")";
        std::cout << "\n";
    }
    return 0;
}

static void printUsage(const char* progName)
{
    std::cout
        << "Vanadium Network Display Control Agent & DXGI VNC Server (Winsock2)\n"
        << "\n"
        << "Usage:\n"
        << "  " << progName << " monitors\n"
        << "  " << progName << " <board_ip> [options] [command [args...]]\n"
        << "  " << progName << " serve [stream-options]\n"
        << "\n"
        << "Control Options:\n"
        << "  -p, --port <port>       Control server TCP port (default: "
        << ControlClient::kDefaultControlPort << ")\n"
        << "      --pin <pin>         6-digit device access PIN shown on HDMI standby screen\n"
        << "  -t, --timeout <ms>      Connect/IO timeout in milliseconds (default: "
        << ControlClient::kDefaultTimeoutMs << ")\n"
        << "  -h, --help              Show this help message\n"
        << "\n"
        << "Commands (omit to launch interactive shell):\n"
        << "  monitors                List available display monitors and resolutions\n"
        << "  stream [stream-options] Start local DXGI VNC server and stream to board (Ctrl+C stops)\n"
        << "  serve  [stream-options] Run standalone local DXGI VNC server without controlling board\n"
        << "  connect <vnc_host> [vnc_port] [vnc_password]\n"
        << "                          Authenticate (with --pin) and connect board to external VNC\n"
        << "  stop                    Authenticate (with --pin) and stop VNC display\n"
        << "  status                  Authenticate (with --pin) and query device status\n"
        << "  capture [output_file]   Download active HDMI framebuffer and save to file\n"
        << "                          (.png default, .bmp, .jpg, or .raw; aliases: screenshot, fb)\n"
        << "  ping                    Send PING health check (no PIN required)\n"
        << "  shell                   Enter interactive command session\n"
        << "\n"
        << "Stream / Serve Options:\n"
        << "      --vnc-port <port>   Local DXGI VNC server TCP port (default: 5900)\n"
        << "      --bind-ip <ip>      Override PC IP sent to board (default: auto-detected)\n"
        << "      --monitor <idx>     Monitor index to capture (default: 0; see 'monitors')\n"
        << "      --crop <spec>       Capture sub-region on large monitor (no scaling if <= 1280x720):\n"
        << "                            center          Centered 1280x720 (or --max-size) region\n"
        << "                            X:Y             1280x720 region starting at (X,Y)\n"
        << "                            X:Y:W:H         Custom WxH region starting at (X,Y)\n"
        << "                          (Commas also accepted when quoted, e.g., \"640,440,1280,720\")\n"
        << "      --quality <1..100>  WIC JPEG quality percent (default: 78; 0 = follow client)\n"
        << "      --422               Use YCbCr 4:2:2 JPEG instead of 4:2:0 (sharper colored text)\n"
        << "      --raw               Send lossless Raw frames instead of Tight JPEG\n"
        << "      --test-pattern      Stream synthetic animated gradient (for FPS benchmarking)\n"
        << "      --fps <n>           Maximum capture FPS cap (default: 60; 0 = uncapped)\n"
        << "      --max-size <WxH>    Downscale captured region to fit WxH (default: 1280x720; 0x0 = native)\n"
        << "\n"
        << "Examples:\n"
        << "  " << progName << " monitors\n"
        << "  " << progName << " 192.168.1.50 --pin 482917 stream\n"
        << "  " << progName << " 192.168.1.50 --pin 482917 stream --monitor 0 --crop 640:440\n"
        << "  " << progName << " 192.168.1.50 --pin 482917 stream --monitor 0 --crop center\n"
        << "  " << progName << " 192.168.1.50 --pin 482917 stream --monitor 0 --crop 0:0:1280:720 --raw\n"
        << "  " << progName << " serve --vnc-port 5900 --crop 640:440\n"
        << "  " << progName << " 192.168.1.50 --pin 482917 capture screen.png\n"
        << "  " << progName << " 192.168.1.50 --pin 482917 capture screen.bmp\n"
        << "  " << progName << " 192.168.1.50 --pin 482917 stop\n";
}

static bool parseStreamOptions(const std::vector<std::string>& args,
                               size_t startIdx,
                               FastVncServerConfig& cfg,
                               std::string& bindIpOverride,
                               std::string& errOut)
{
    for (size_t i = startIdx; i < args.size(); ++i)
    {
        const std::string& a = args[i];
        if (a == "--vnc-port")
        {
            if (i + 1 >= args.size() || !parsePort(args[++i], cfg.listenPort, true))
            {
                errOut = "Invalid value for --vnc-port";
                return false;
            }
        }
        else if (a == "--bind-ip")
        {
            if (i + 1 >= args.size())
            {
                errOut = "Missing value for --bind-ip";
                return false;
            }
            bindIpOverride = args[++i];
        }
        else if (a == "--monitor")
        {
            if (i + 1 >= args.size())
            {
                errOut = "Missing value for --monitor";
                return false;
            }
            char* endPtr = nullptr;
            long val = std::strtol(args[++i].c_str(), &endPtr, 10);
            if (!endPtr || *endPtr != '\0' || val < 0 || val > 16)
            {
                errOut = "Invalid value for --monitor";
                return false;
            }
            cfg.monitorIndex = static_cast<int>(val);
        }
        else if (a == "--crop")
        {
            if (i + 1 >= args.size() || !parseCrop(args[++i], cfg.crop))
            {
                errOut = "Invalid value for --crop (expected 'center', 'X:Y', or 'X:Y:W:H')";
                return false;
            }
        }
        else if (a == "--quality")
        {
            if (i + 1 >= args.size())
            {
                errOut = "Missing value for --quality";
                return false;
            }
            char* endPtr = nullptr;
            long val = std::strtol(args[++i].c_str(), &endPtr, 10);
            if (!endPtr || *endPtr != '\0' || val < 0 || val > 100)
            {
                errOut = "Invalid value for --quality (expected 0..100)";
                return false;
            }
            cfg.jpegQuality = static_cast<int>(val);
        }
        else if (a == "--422")
        {
            cfg.use420 = false;
        }
        else if (a == "--raw")
        {
            cfg.forceRaw = true;
        }
        else if (a == "--test-pattern")
        {
            cfg.testPattern = true;
        }
        else if (a == "--fps")
        {
            if (i + 1 >= args.size())
            {
                errOut = "Missing value for --fps";
                return false;
            }
            char* endPtr = nullptr;
            long val = std::strtol(args[++i].c_str(), &endPtr, 10);
            if (!endPtr || *endPtr != '\0' || val < 0 || val > 240)
            {
                errOut = "Invalid value for --fps (expected 0..240)";
                return false;
            }
            cfg.maxFps = static_cast<uint32_t>(val);
        }
        else if (a == "--max-size")
        {
            if (i + 1 >= args.size() || !parseSize(args[++i], cfg.maxWidth, cfg.maxHeight))
            {
                errOut = "Invalid value for --max-size (expected WxH, e.g., 1280x720)";
                return false;
            }
        }
        else
        {
            errOut = "Unknown stream option '" + a + "'";
            return false;
        }
    }
    return true;
}

static int runInteractiveShell(ControlClient& client)
{
    std::cout << "Interactive mode. Type HELP for commands, or QUIT to exit.\n";

    std::string line;
    while (client.isConnected())
    {
        std::cout << "vanadium> " << std::flush;
        if (!std::getline(std::cin, line))
            break;

        // Trim leading and trailing whitespace
        size_t start = line.find_first_not_of(" \t\r\n");
        if (start == std::string::npos)
            continue;
        size_t end = line.find_last_not_of(" \t\r\n");
        line = line.substr(start, end - start + 1);

        std::string lower = toLowerCopy(line);
        std::string resp;
        std::string err;

        if (lower == "quit" || lower == "exit")
        {
            if (client.quit(resp, err))
                std::cout << "< " << resp << "\n";
            break;
        }

        // Handle local framebuffer download commands inside the interactive shell
        size_t sp = lower.find_first_of(" \t");
        std::string verb = (sp == std::string::npos) ? lower : lower.substr(0, sp);
        if (verb == "capture" || verb == "screenshot" || verb == "framebuffer" || verb == "fb")
        {
            std::string fileArg;
            if (sp != std::string::npos)
            {
                size_t argStart = line.find_first_not_of(" \t", sp);
                if (argStart != std::string::npos)
                    fileArg = line.substr(argStart);
            }
            if (!performFramebufferCapture(client, fileArg, err))
                std::cerr << "Error: " << err << "\n";
            continue;
        }

        if (!client.sendCommand(line, resp, err))
        {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }

        std::cout << "< " << resp << "\n";
    }

    return 0;
}

static void sendCleanStopToBoard(const std::string& boardHost,
                                 uint16_t ctrlPort,
                                 uint32_t timeoutMs,
                                 const std::string& pin)
{
    ControlClient stopClient;
    std::string banner, resp, err;
    if (!stopClient.connectToDevice(boardHost, ctrlPort, timeoutMs, banner, err))
        return;

    if (!pin.empty())
        stopClient.authenticate(pin, resp, err);

    if (stopClient.stopVnc(resp, err))
        std::cout << "[Agent] Board STOP -> " << resp << "\n";

    stopClient.quit(resp, err);
}

} // anonymous namespace

int main(int argc, char* argv[])
{
    // Request physical monitor coordinates on high-DPI Windows displays
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    if (argc < 2)
    {
        printUsage(argv[0]);
        return 1;
    }

    // Standalone commands that do not require <board_ip>
    std::string firstArgLower = toLowerCopy(argv[1]);
    if (firstArgLower == "monitors" || firstArgLower == "list-monitors")
    {
        return printMonitorList();
    }

    if (firstArgLower == "serve")
    {
        std::vector<std::string> serveArgs;
        for (int i = 2; i < argc; ++i)
        {
            std::string a = argv[i];
            if (a == "-h" || a == "--help")
            {
                printUsage(argv[0]);
                return 0;
            }
            serveArgs.push_back(a);
        }

        FastVncServerConfig cfg;
        std::string dummyBindIp;
        std::string optErr;
        if (!parseStreamOptions(serveArgs, 0, cfg, dummyBindIp, optErr))
        {
            std::cerr << "Error: " << optErr << "\n";
            return 1;
        }

        std::string err;
        if (!ControlClient::initWinsock(err))
        {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }

        SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
        g_stopRequested.store(false);

        int exitCode = 0;
        {
            FastVncServer server;
            if (!server.start(cfg, err))
            {
                std::cerr << "Error: " << err << "\n";
                exitCode = 1;
            }
            else
            {
                std::cout << "[Server] Ready. Waiting for VNC client connections (press Ctrl+C to stop)...\n";
                server.run(g_stopRequested, false);
                server.stop();
            }
        }

        ControlClient::cleanupWinsock();
        return exitCode;
    }

    std::string boardHost;
    uint16_t    ctrlPort  = ControlClient::kDefaultControlPort;
    uint32_t    timeoutMs = ControlClient::kDefaultTimeoutMs;
    std::string pin;
    std::vector<std::string> cmdArgs;

    // Parse command-line arguments
    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];

        if (cmdArgs.empty())
        {
            if (arg == "-h" || arg == "--help")
            {
                printUsage(argv[0]);
                return 0;
            }
            if (arg == "-p" || arg == "--port")
            {
                if (i + 1 >= argc || !parsePort(argv[++i], ctrlPort))
                {
                    std::cerr << "Error: Invalid value for " << arg << "\n";
                    return 1;
                }
                continue;
            }
            if (arg == "--pin")
            {
                if (i + 1 >= argc)
                {
                    std::cerr << "Error: Missing value for --pin\n";
                    return 1;
                }
                pin = argv[++i];
                continue;
            }
            if (arg == "-t" || arg == "--timeout")
            {
                if (i + 1 >= argc)
                {
                    std::cerr << "Error: Missing value for " << arg << "\n";
                    return 1;
                }
                long parsed = std::strtol(argv[++i], nullptr, 10);
                if (parsed <= 0)
                {
                    std::cerr << "Error: Timeout must be a positive integer (ms)\n";
                    return 1;
                }
                timeoutMs = static_cast<uint32_t>(parsed);
                continue;
            }
            if (boardHost.empty())
            {
                boardHost = arg;
                continue;
            }
        }

        cmdArgs.push_back(arg);
    }

    if (boardHost.empty())
    {
        std::cerr << "Error: Missing board IP/host.\n\n";
        printUsage(argv[0]);
        return 1;
    }

    // Initialize Winsock2
    std::string err;
    if (!ControlClient::initWinsock(err))
    {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }

    int exitCode = 0;
    {
        ControlClient client;
        std::string banner;
        if (!client.connectToDevice(boardHost, ctrlPort, timeoutMs, banner, err))
        {
            std::cerr << "Error: " << err << "\n";
            ControlClient::cleanupWinsock();
            return 1;
        }

        std::cout << "Connected to " << boardHost << ":" << ctrlPort << "\n";
        std::cout << "< " << banner << "\n";

        // Authenticate automatically when --pin is supplied
        if (!pin.empty())
        {
            std::string authResp;
            if (!client.authenticate(pin, authResp, err))
            {
                std::cerr << "Error: " << err << "\n";
                exitCode = 1;
            }
            else
            {
                std::cout << "< " << authResp << "\n";
                if (!ControlClient::isOkResponse(authResp))
                    exitCode = 2;
            }
        }

        // Dispatch one-shot command, streaming mode, or interactive shell
        if (exitCode == 0 && (cmdArgs.empty() || toLowerCopy(cmdArgs[0]) == "shell"))
        {
            exitCode = runInteractiveShell(client);
        }
        else if (exitCode == 0 && toLowerCopy(cmdArgs[0]) == "stream")
        {
            if (pin.empty())
            {
                std::cerr << "Error: 'stream' requires --pin <pin>\n";
                exitCode = 1;
            }
            else
            {
                FastVncServerConfig cfg;
                std::string localIp;
                std::string optErr;
                if (!parseStreamOptions(cmdArgs, 1, cfg, localIp, optErr))
                {
                    std::cerr << "Error: " << optErr << "\n";
                    exitCode = 1;
                }
                else
                {
                    if (localIp.empty() && !client.getLocalIp(localIp))
                    {
                        std::cerr << "Error: Failed to detect local IP; specify --bind-ip <ip>\n";
                        exitCode = 1;
                    }
                    else
                    {
                        SetConsoleCtrlHandler(consoleCtrlHandler, TRUE);
                        g_stopRequested.store(false);

                        FastVncServer server;
                        if (!server.start(cfg, err))
                        {
                            std::cerr << "Error: " << err << "\n";
                            exitCode = 1;
                        }
                        else
                        {
                            std::string resp;
                            uint16_t actualVncPort = server.getListenPort();
                            std::cout << "[Agent] Directing board to connect to "
                                      << localIp << ":" << actualVncPort << "\n";

                            if (!client.startVnc(localIp, actualVncPort, "", resp, err))
                            {
                                std::cerr << "Error: " << err << "\n";
                                exitCode = 1;
                            }
                            else
                            {
                                std::cout << "< " << resp << "\n";
                                if (!ControlClient::isOkResponse(resp))
                                {
                                    exitCode = 2;
                                }
                                else
                                {
                                    // Close control connection while streaming so it never hits idle timeout
                                    std::string byeResp, byeErr;
                                    client.quit(byeResp, byeErr);

                                    std::cout << "[Agent] Streaming active (press Ctrl+C to stop)...\n";
                                    server.run(g_stopRequested, true);
                                    server.stop();

                                    // Return board HDMI display cleanly to standby on Ctrl+C
                                    if (g_stopRequested.load())
                                    {
                                        std::cout << "\n[Agent] Stopping remote display...\n";
                                        sendCleanStopToBoard(boardHost, ctrlPort, timeoutMs, pin);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        else if (exitCode == 0)
        {
            std::string verb = toLowerCopy(cmdArgs[0]);
            std::string resp;
            bool ioOk = false;
            bool handledDirectly = false;

            if (verb == "ping")
            {
                ioOk = client.ping(resp, err);
            }
            else if (verb == "help")
            {
                ioOk = client.help(resp, err);
            }
            else if (verb == "status")
            {
                if (pin.empty())
                {
                    std::cerr << "Error: 'status' requires --pin <pin>\n";
                    exitCode = 1;
                }
                else
                {
                    ioOk = client.getStatus(resp, err);
                }
            }
            else if (verb == "capture" || verb == "screenshot" || verb == "framebuffer" || verb == "fb")
            {
                if (pin.empty())
                {
                    std::cerr << "Error: '" << verb << "' requires --pin <pin>\n";
                    exitCode = 1;
                }
                else
                {
                    std::string outPath = (cmdArgs.size() >= 2) ? cmdArgs[1] : "";
                    if (!performFramebufferCapture(client, outPath, err))
                    {
                        std::cerr << "Error: " << err << "\n";
                        exitCode = 1;
                    }
                    else
                    {
                        handledDirectly = true;
                    }
                }
            }
            else if (verb == "stop" || verb == "disconnect")
            {
                if (pin.empty())
                {
                    std::cerr << "Error: 'stop' requires --pin <pin>\n";
                    exitCode = 1;
                }
                else
                {
                    ioOk = client.stopVnc(resp, err);
                }
            }
            else if (verb == "connect")
            {
                if (pin.empty())
                {
                    std::cerr << "Error: 'connect' requires --pin <pin>\n";
                    exitCode = 1;
                }
                else if (cmdArgs.size() < 2)
                {
                    std::cerr << "Error: Usage: connect <vnc_host> [vnc_port] [vnc_password]\n";
                    exitCode = 1;
                }
                else
                {
                    std::string vncHost = cmdArgs[1];
                    uint16_t vncPort = ControlClient::kDefaultVncPort;
                    std::string vncPass;

                    if (cmdArgs.size() >= 3)
                    {
                        if (!parsePort(cmdArgs[2], vncPort))
                        {
                            std::cerr << "Error: Invalid VNC port '" << cmdArgs[2] << "'\n";
                            exitCode = 1;
                        }
                    }

                    if (exitCode == 0 && !handledDirectly)
                    {
                        if (cmdArgs.size() >= 4)
                            vncPass = cmdArgs[3];

                        ioOk = client.startVnc(vncHost, vncPort, vncPass, resp, err);
                    }
                }
            }
            else
            {
                std::cerr << "Error: Unknown command '" << cmdArgs[0] << "'\n";
                exitCode = 1;
            }

            if (exitCode == 0 && !handledDirectly)
            {
                if (!ioOk)
                {
                    std::cerr << "Error: " << err << "\n";
                    exitCode = 1;
                }
                else
                {
                    std::cout << "< " << resp << "\n";
                    if (!ControlClient::isOkResponse(resp))
                        exitCode = 2;
                }
            }

            if (client.isConnected())
            {
                std::string byeResp;
                std::string byeErr;
                client.quit(byeResp, byeErr);
            }
        }
    }

    ControlClient::cleanupWinsock();
    return exitCode;
}
