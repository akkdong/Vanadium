# Vanadium Control Agent & DXGI VNC Server

Windows Winsock2 command-line/interactive control agent with an embedded **Direct3D 11 / DXGI Desktop Duplication VNC (RFB 3.8) server** for Vanadium Network Display.

## Build (Windows, CMake + MSVC)

```powershell
cmake -S . -B build
cmake --build build --config Release
```

Output binary: `build/Release/vanadium-agent.exe`

## Usage

### 1. List Available Monitors

```powershell
vanadium-agent.exe monitors
```

### 2. One-Command Live Streaming (Recommended)

Starts the built-in DXGI Desktop Duplication server, auto-detects the PC's LAN IP, authenticates with the board's 6-digit PIN, and directs the board to connect automatically. Press `Ctrl+C` to stop and return HDMI to Standby mode.

```powershell
# Default: 1280x720 aspect-fit, Tight + WIC JPEG (Q=78, 4:2:0)
vanadium-agent.exe 192.168.1.50 --pin 482917 stream

# Crop a 1:1 native 1280x720 region on a larger monitor (zero downscaling)
vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 0 --crop 640:440
vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 0 --crop center
vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 0 --crop 100:100:1280:720

# Higher quality / 4:2:2 chroma for crisp colored text
vanadium-agent.exe 192.168.1.50 --pin 482917 stream --quality 85 --422

# Lossless Raw mode (zero JPEG artifacts)
vanadium-agent.exe 192.168.1.50 --pin 482917 stream --raw

# Select secondary monitor (index 1) or benchmark with synthetic pattern
vanadium-agent.exe 192.168.1.50 --pin 482917 stream --monitor 1
vanadium-agent.exe 192.168.1.50 --pin 482917 stream --test-pattern
```

### 2. Standalone DXGI VNC Server Mode

```powershell
vanadium-agent.exe serve --vnc-port 5900 --quality 78
```

### 3. Board Control & Framebuffer Capture Commands

```powershell
vanadium-agent.exe 192.168.1.50 ping
vanadium-agent.exe 192.168.1.50 --pin 482917 status
vanadium-agent.exe 192.168.1.50 --pin 482917 capture screen.png
vanadium-agent.exe 192.168.1.50 --pin 482917 capture screen.bmp
vanadium-agent.exe 192.168.1.50 --pin 482917 capture dump.raw
vanadium-agent.exe 192.168.1.50 --pin 482917 connect 192.168.1.100 5900 mypass
vanadium-agent.exe 192.168.1.50 --pin 482917 stop
vanadium-agent.exe 192.168.1.50 --pin 482917
```

> Note: On Windows laptops with hybrid GPUs (Intel/AMD iGPU + NVIDIA dGPU), if DXGI Desktop Duplication reports `DXGI_ERROR_UNSUPPORTED` and falls back to GDI, assign `vanadium-agent.exe` to **Power Saving (integrated GPU)** in Windows *Graphics Settings*.
