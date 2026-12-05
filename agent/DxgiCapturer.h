// DxgiCapturer.h
// High-speed Windows DXGI Desktop Duplication screen capturer with cursor compositing,
// optional aspect-preserving downscale (default 1280x720), and GDI fallback.
//

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

struct MonitorInfo
{
    int         index     = 0;
    std::string adapterName;
    std::string deviceName;
    int         left      = 0;
    int         top       = 0;
    uint16_t    width     = 0;
    uint16_t    height    = 0;
    bool        isPrimary = false;
};

struct CropConfig
{
    bool     enabled = false;
    bool     center  = false;
    uint16_t x       = 0;
    uint16_t y       = 0;
    uint16_t w       = 0; // 0 = use maxWidth (default 1280)
    uint16_t h       = 0; // 0 = use maxHeight (default 720)
};

struct CaptureRect
{
    uint16_t x;
    uint16_t y;
    uint16_t w;
    uint16_t h;
};

struct CapturedFrame
{
    // Output framebuffer in little-endian BGRA / XRGB8888 (4 bytes per pixel, top-down)
    const uint32_t* pixels = nullptr;
    uint16_t        width  = 0;
    uint16_t        height = 0;
    bool            changed = false;
    CaptureRect     dirty  = {0, 0, 0, 0};
};

class DxgiCapturer
{
public:
    DxgiCapturer();
    ~DxgiCapturer();

    DxgiCapturer(const DxgiCapturer&) = delete;
    DxgiCapturer& operator=(const DxgiCapturer&) = delete;

    // Enumerate available monitors in the exact index order used by init().
    static bool enumerateMonitors(std::vector<MonitorInfo>& outMonitors, std::string& errOut);

    // Initialize DXGI Desktop Duplication for the specified monitor index (0 = primary).
    // If crop.enabled is true, captures only the specified sub-region of the monitor.
    // If maxWidth/maxHeight > 0 and captured region exceeds them, output is scaled to fit.
    // Falls back to GDI BitBlt if DXGI is unavailable on the system.
    bool init(int monitorIndex,
              uint16_t maxWidth,
              uint16_t maxHeight,
              const CropConfig& crop,
              std::string& errOut);

    void shutdown();

    // Acquire the next desktop frame (waits up to timeoutMs for a new frame).
    // When forceFull is true, always returns the full frame as dirty even if unchanged.
    bool captureFrame(uint32_t timeoutMs,
                      bool forceFull,
                      CapturedFrame& frameOut,
                      std::string& errOut);

    uint16_t getOutputWidth() const  { return m_outW; }
    uint16_t getOutputHeight() const { return m_outH; }
    uint16_t getSourceWidth() const  { return m_srcW; }
    uint16_t getSourceHeight() const { return m_srcH; }
    uint16_t getMonitorWidth() const { return m_monW; }
    uint16_t getMonitorHeight() const { return m_monH; }
    uint16_t getCropX() const        { return m_cropX; }
    uint16_t getCropY() const        { return m_cropY; }
    bool     isCropped() const       { return m_cropX != 0 || m_cropY != 0 || m_srcW != m_monW || m_srcH != m_monH; }
    bool     isUsingDxgi() const     { return m_usingDxgi; }

private:
    bool initDxgi(int monitorIndex, std::string& errOut);
    bool initGdiFallback(int monitorIndex, std::string& errOut);
    bool reinitDxgi(std::string& errOut);
    bool resolveCropBounds(std::string& errOut);
    void computeOutputDimensions();
    bool captureDxgi(uint32_t timeoutMs, bool forceFull, CapturedFrame& frameOut, std::string& errOut);
    bool captureGdi(bool forceFull, CapturedFrame& frameOut, std::string& errOut);
    void updateCursorShape(const DXGI_OUTDUPL_FRAME_INFO& info);
    void compositeCursor(uint32_t* bgraBuf, uint16_t w, uint16_t h);
    void scaleSourceToOutput(const uint32_t* src, uint16_t srcW, uint16_t srcH,
                             uint32_t* dst, uint16_t dstW, uint16_t dstH,
                             const CaptureRect& srcDirty, CaptureRect& dstDirty);
    bool diffAndCopyGdi(const uint32_t* src, CaptureRect& dirtyOut);

private:
    int        m_monitorIndex;
    CropConfig m_cropCfg;
    uint16_t   m_maxW;
    uint16_t   m_maxH;
    uint16_t   m_monW;
    uint16_t   m_monH;
    uint16_t   m_cropX;
    uint16_t   m_cropY;
    uint16_t   m_srcW;
    uint16_t   m_srcH;
    uint16_t   m_outW;
    uint16_t   m_outH;
    int      m_monitorLeft;
    int      m_monitorTop;
    bool     m_usingDxgi;
    bool     m_hasValidFrame;

    // Direct3D 11 / DXGI Desktop Duplication state
    Microsoft::WRL::ComPtr<ID3D11Device>           m_device;
    Microsoft::WRL::ComPtr<ID3D11DeviceContext>    m_context;
    Microsoft::WRL::ComPtr<IDXGIOutputDuplication> m_dupl;
    Microsoft::WRL::ComPtr<ID3D11Texture2D>        m_stagingTex;
    std::vector<uint8_t>                           m_metaBuf;

    // Cursor state for DXGI pointer compositing
    std::vector<uint8_t>               m_cursorShapeBuf;
    DXGI_OUTDUPL_POINTER_SHAPE_INFO    m_cursorShapeInfo;
    bool                               m_cursorVisible;
    int                                m_cursorX;
    int                                m_cursorY;
    bool                               m_hasCursorShape;
    bool                               m_prevCursorVisible;
    CaptureRect                        m_prevCursorRect;

    // GDI fallback state
    HDC      m_screenDc;
    HDC      m_memDc;
    HBITMAP  m_dibBitmap;
    HGDIOBJ  m_oldBitmap;
    void*    m_dibBits;

    // Persistent source (clean desktop without cursor), cursor-composited, and scaled buffers
    std::vector<uint32_t> m_desktopBuf;
    std::vector<uint32_t> m_composedBuf;
    std::vector<uint32_t> m_scaledBuf;
};
