// DxgiCapturer.cpp
// Windows Direct3D 11 + DXGI 1.2 Desktop Duplication screen capturer implementation.
//

#include "DxgiCapturer.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

static std::string formatHresult(HRESULT hr)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "HRESULT 0x%08lX", static_cast<unsigned long>(hr));
    return std::string(buf);
}

static void expandRect(CaptureRect& dst, bool& valid, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    if (w == 0 || h == 0)
        return;

    uint16_t x2 = static_cast<uint16_t>(x + w);
    uint16_t y2 = static_cast<uint16_t>(y + h);

    if (!valid)
    {
        dst.x = x;
        dst.y = y;
        dst.w = w;
        dst.h = h;
        valid = true;
    }
    else
    {
        uint16_t curX2 = static_cast<uint16_t>(dst.x + dst.w);
        uint16_t curY2 = static_cast<uint16_t>(dst.y + dst.h);
        uint16_t nx1 = (x < dst.x) ? x : dst.x;
        uint16_t ny1 = (y < dst.y) ? y : dst.y;
        uint16_t nx2 = (x2 > curX2) ? x2 : curX2;
        uint16_t ny2 = (y2 > curY2) ? y2 : curY2;
        dst.x = nx1;
        dst.y = ny1;
        dst.w = static_cast<uint16_t>(nx2 - nx1);
        dst.h = static_cast<uint16_t>(ny2 - ny1);
    }
}

static std::string wideToUtf8(const wchar_t* wstr)
{
    if (!wstr || !wstr[0])
        return std::string();
    int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1)
        return std::string();
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, &out[0], needed, nullptr, nullptr);
    return out;
}

struct MonitorListCtx
{
    std::vector<MonitorInfo>* list;
};

static BOOL CALLBACK monitorListEnumProc(HMONITOR hMon, HDC /*hdc*/, LPRECT lprc, LPARAM data)
{
    MonitorListCtx* ctx = reinterpret_cast<MonitorListCtx*>(data);
    MONITORINFOEXW mi;
    std::memset(&mi, 0, sizeof(mi));
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(hMon, &mi);

    MonitorInfo info;
    info.index       = static_cast<int>(ctx->list->size());
    info.adapterName = "GDI Display";
    info.deviceName  = wideToUtf8(mi.szDevice);
    info.left        = static_cast<int>(lprc->left);
    info.top         = static_cast<int>(lprc->top);
    info.width       = static_cast<uint16_t>(lprc->right - lprc->left);
    info.height      = static_cast<uint16_t>(lprc->bottom - lprc->top);
    info.isPrimary   = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    ctx->list->push_back(info);
    return TRUE;
}

struct MonitorEnumCtx
{
    int  targetIdx;
    int  currentIdx;
    bool found;
    RECT rc;
};

static BOOL CALLBACK monitorEnumProc(HMONITOR /*hMon*/, HDC /*hdc*/, LPRECT lprc, LPARAM data)
{
    MonitorEnumCtx* ctx = reinterpret_cast<MonitorEnumCtx*>(data);
    if (ctx->currentIdx == ctx->targetIdx)
    {
        ctx->rc    = *lprc;
        ctx->found = true;
        return FALSE;
    }
    ctx->currentIdx++;
    return TRUE;
}

} // anonymous namespace

DxgiCapturer::DxgiCapturer()
    : m_monitorIndex(0)
    , m_maxW(1280)
    , m_maxH(720)
    , m_monW(0)
    , m_monH(0)
    , m_cropX(0)
    , m_cropY(0)
    , m_srcW(0)
    , m_srcH(0)
    , m_outW(0)
    , m_outH(0)
    , m_monitorLeft(0)
    , m_monitorTop(0)
    , m_usingDxgi(false)
    , m_hasValidFrame(false)
    , m_cursorVisible(false)
    , m_cursorX(0)
    , m_cursorY(0)
    , m_hasCursorShape(false)
    , m_prevCursorVisible(false)
    , m_prevCursorRect{0, 0, 0, 0}
    , m_screenDc(nullptr)
    , m_memDc(nullptr)
    , m_dibBitmap(nullptr)
    , m_oldBitmap(nullptr)
    , m_dibBits(nullptr)
{
    std::memset(&m_cursorShapeInfo, 0, sizeof(m_cursorShapeInfo));
}

DxgiCapturer::~DxgiCapturer()
{
    shutdown();
}

void DxgiCapturer::shutdown()
{
    m_dupl.Reset();
    m_stagingTex.Reset();
    m_context.Reset();
    m_device.Reset();

    if (m_memDc)
    {
        if (m_oldBitmap)
            SelectObject(m_memDc, m_oldBitmap);
        DeleteDC(m_memDc);
        m_memDc = nullptr;
        m_oldBitmap = nullptr;
    }
    if (m_dibBitmap)
    {
        DeleteObject(m_dibBitmap);
        m_dibBitmap = nullptr;
        m_dibBits = nullptr;
    }
    if (m_screenDc)
    {
        ReleaseDC(nullptr, m_screenDc);
        m_screenDc = nullptr;
    }

    m_usingDxgi     = false;
    m_hasValidFrame = false;
}

bool DxgiCapturer::enumerateMonitors(std::vector<MonitorInfo>& outMonitors, std::string& errOut)
{
    outMonitors.clear();

    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr) && factory)
    {
        int idx = 0;
        for (UINT a = 0; ; ++a)
        {
            Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
            if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND)
                break;

            DXGI_ADAPTER_DESC1 aDesc;
            std::memset(&aDesc, 0, sizeof(aDesc));
            adapter->GetDesc1(&aDesc);
            std::string adapterStr = wideToUtf8(aDesc.Description);

            for (UINT o = 0; ; ++o)
            {
                Microsoft::WRL::ComPtr<IDXGIOutput> output;
                if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND)
                    break;

                DXGI_OUTPUT_DESC oDesc;
                std::memset(&oDesc, 0, sizeof(oDesc));
                if (FAILED(output->GetDesc(&oDesc)))
                    continue;

                MonitorInfo info;
                info.index       = idx++;
                info.adapterName = adapterStr;
                info.deviceName  = wideToUtf8(oDesc.DeviceName);
                info.left        = static_cast<int>(oDesc.DesktopCoordinates.left);
                info.top         = static_cast<int>(oDesc.DesktopCoordinates.top);
                info.width       = static_cast<uint16_t>(oDesc.DesktopCoordinates.right - oDesc.DesktopCoordinates.left);
                info.height      = static_cast<uint16_t>(oDesc.DesktopCoordinates.bottom - oDesc.DesktopCoordinates.top);
                info.isPrimary   = (info.left == 0 && info.top == 0);
                outMonitors.push_back(info);
            }
        }
    }

    if (outMonitors.empty())
    {
        MonitorListCtx ctx{ &outMonitors };
        EnumDisplayMonitors(nullptr, nullptr, monitorListEnumProc, reinterpret_cast<LPARAM>(&ctx));
    }

    if (outMonitors.empty())
    {
        errOut = "No active display monitors detected";
        return false;
    }

    return true;
}

bool DxgiCapturer::resolveCropBounds(std::string& errOut)
{
    if (!m_cropCfg.enabled)
    {
        m_cropX = 0;
        m_cropY = 0;
        m_srcW  = m_monW;
        m_srcH  = m_monH;
        return true;
    }

    uint16_t reqW = m_cropCfg.w;
    uint16_t reqH = m_cropCfg.h;
    if (reqW == 0) reqW = (m_maxW > 0) ? m_maxW : 1280;
    if (reqH == 0) reqH = (m_maxH > 0) ? m_maxH : 720;

    if (reqW > m_monW) reqW = m_monW;
    if (reqH > m_monH) reqH = m_monH;

    if (m_cropCfg.center)
    {
        m_cropX = static_cast<uint16_t>((m_monW - reqW) / 2u);
        m_cropY = static_cast<uint16_t>((m_monH - reqH) / 2u);
        m_srcW  = reqW;
        m_srcH  = reqH;
        return true;
    }

    if (m_cropCfg.x >= m_monW || m_cropCfg.y >= m_monH)
    {
        errOut = "Crop origin (" + std::to_string(m_cropCfg.x) + "," + std::to_string(m_cropCfg.y) +
                 ") is outside monitor bounds (" + std::to_string(m_monW) + "x" + std::to_string(m_monH) + ")";
        return false;
    }

    m_cropX = m_cropCfg.x;
    m_cropY = m_cropCfg.y;
    m_srcW  = static_cast<uint16_t>((std::min)(static_cast<int>(reqW), static_cast<int>(m_monW - m_cropX)));
    m_srcH  = static_cast<uint16_t>((std::min)(static_cast<int>(reqH), static_cast<int>(m_monH - m_cropY)));

    if (m_srcW < 16 || m_srcH < 16)
    {
        errOut = "Cropped region (" + std::to_string(m_srcW) + "x" + std::to_string(m_srcH) + ") is too small";
        return false;
    }
    return true;
}

void DxgiCapturer::computeOutputDimensions()
{
    if (m_maxW == 0 || m_maxH == 0 || (m_srcW <= m_maxW && m_srcH <= m_maxH))
    {
        m_outW = m_srcW;
        m_outH = m_srcH;
    }
    else
    {
        // Aspect-preserving fit within maxW x maxH, rounded to even pixels for 4:2:0 JPEG
        double scaleX = static_cast<double>(m_maxW) / static_cast<double>(m_srcW);
        double scaleY = static_cast<double>(m_maxH) / static_cast<double>(m_srcH);
        double scale  = (scaleX < scaleY) ? scaleX : scaleY;

        uint16_t w = static_cast<uint16_t>(static_cast<double>(m_srcW) * scale + 0.5);
        uint16_t h = static_cast<uint16_t>(static_cast<double>(m_srcH) * scale + 0.5);
        w &= static_cast<uint16_t>(~1U);
        h &= static_cast<uint16_t>(~1U);
        if (w < 16) w = 16;
        if (h < 16) h = 16;
        if (w > m_maxW) w = m_maxW;
        if (h > m_maxH) h = m_maxH;

        m_outW = w;
        m_outH = h;
    }

    const size_t srcPixels = static_cast<size_t>(m_srcW) * static_cast<size_t>(m_srcH);
    const size_t outPixels = static_cast<size_t>(m_outW) * static_cast<size_t>(m_outH);
    m_desktopBuf.assign(srcPixels, 0xFF000000u);
    m_composedBuf.assign(srcPixels, 0xFF000000u);
    if (m_outW != m_srcW || m_outH != m_srcH)
        m_scaledBuf.assign(outPixels, 0xFF000000u);
    else
        m_scaledBuf.clear();
}

bool DxgiCapturer::init(int monitorIndex,
                        uint16_t maxWidth,
                        uint16_t maxHeight,
                        const CropConfig& crop,
                        std::string& errOut)
{
    shutdown();
    m_monitorIndex = (monitorIndex >= 0) ? monitorIndex : 0;
    m_maxW         = maxWidth;
    m_maxH         = maxHeight;
    m_cropCfg      = crop;

    std::string dxgiErr;
    if (initDxgi(m_monitorIndex, dxgiErr))
    {
        m_usingDxgi = true;
        return true;
    }

    // Propagate explicit crop bounds validation errors immediately without falling back
    if (dxgiErr.find("Crop ") == 0 || dxgiErr.find("Cropped ") == 0)
    {
        errOut = dxgiErr;
        return false;
    }

    // Fall back to GDI BitBlt if DXGI Desktop Duplication is unavailable
    std::string gdiErr;
    if (initGdiFallback(m_monitorIndex, gdiErr))
    {
        m_usingDxgi = false;
        errOut = "DXGI unavailable (" + dxgiErr + "); using GDI fallback";
        return true;
    }

    errOut = "DXGI init failed (" + dxgiErr + ") and GDI fallback failed (" + gdiErr + ")";
    return false;
}

bool DxgiCapturer::initDxgi(int monitorIndex, std::string& errOut)
{
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr))
    {
        errOut = "CreateDXGIFactory1 failed: " + formatHresult(hr);
        return false;
    }

    // Locate the adapter and output corresponding to monitorIndex
    Microsoft::WRL::ComPtr<IDXGIAdapter1> targetAdapter;
    Microsoft::WRL::ComPtr<IDXGIOutput>   targetOutput;
    int outputCounter = 0;

    for (UINT a = 0; ; ++a)
    {
        Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND)
            break;

        for (UINT o = 0; ; ++o)
        {
            Microsoft::WRL::ComPtr<IDXGIOutput> output;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND)
                break;

            if (outputCounter == monitorIndex)
            {
                targetAdapter = adapter;
                targetOutput  = output;
                break;
            }
            ++outputCounter;
        }
        if (targetOutput)
            break;
    }

    if (!targetAdapter || !targetOutput)
    {
        errOut = "Monitor index " + std::to_string(monitorIndex) + " not found";
        return false;
    }

    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL actualLevel = D3D_FEATURE_LEVEL_11_0;

    hr = D3D11CreateDevice(
        targetAdapter.Get(),
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        0,
        featureLevels,
        static_cast<UINT>(sizeof(featureLevels) / sizeof(featureLevels[0])),
        D3D11_SDK_VERSION,
        &m_device,
        &actualLevel,
        &m_context);
    if (FAILED(hr))
    {
        errOut = "D3D11CreateDevice failed: " + formatHresult(hr);
        return false;
    }

    Microsoft::WRL::ComPtr<IDXGIOutput1> output1;
    hr = targetOutput.As(&output1);
    if (FAILED(hr))
    {
        errOut = "QueryInterface(IDXGIOutput1) failed: " + formatHresult(hr);
        return false;
    }

    hr = output1->DuplicateOutput(m_device.Get(), &m_dupl);
    if (FAILED(hr))
    {
        errOut = "DuplicateOutput failed: " + formatHresult(hr);
        return false;
    }

    DXGI_OUTDUPL_DESC duplDesc;
    m_dupl->GetDesc(&duplDesc);

    m_monW = static_cast<uint16_t>(duplDesc.ModeDesc.Width);
    m_monH = static_cast<uint16_t>(duplDesc.ModeDesc.Height);
    if (m_monW == 0 || m_monH == 0)
    {
        DXGI_OUTPUT_DESC outDesc;
        targetOutput->GetDesc(&outDesc);
        m_monW = static_cast<uint16_t>(outDesc.DesktopCoordinates.right - outDesc.DesktopCoordinates.left);
        m_monH = static_cast<uint16_t>(outDesc.DesktopCoordinates.bottom - outDesc.DesktopCoordinates.top);
    }

    if (!resolveCropBounds(errOut))
        return false;

    D3D11_TEXTURE2D_DESC texDesc;
    std::memset(&texDesc, 0, sizeof(texDesc));
    texDesc.Width              = m_srcW;
    texDesc.Height             = m_srcH;
    texDesc.MipLevels          = 1;
    texDesc.ArraySize          = 1;
    texDesc.Format             = DXGI_FORMAT_B8G8R8A8_UNORM;
    texDesc.SampleDesc.Count   = 1;
    texDesc.Usage              = D3D11_USAGE_STAGING;
    texDesc.CPUAccessFlags     = D3D11_CPU_ACCESS_READ;

    hr = m_device->CreateTexture2D(&texDesc, nullptr, &m_stagingTex);
    if (FAILED(hr))
    {
        errOut = "CreateTexture2D(staging) failed: " + formatHresult(hr);
        return false;
    }

    computeOutputDimensions();
    m_hasValidFrame     = false;
    m_cursorVisible     = false;
    m_hasCursorShape    = false;
    m_prevCursorVisible = false;
    return true;
}

bool DxgiCapturer::reinitDxgi(std::string& errOut)
{
    m_dupl.Reset();
    m_stagingTex.Reset();
    m_context.Reset();
    m_device.Reset();
    return initDxgi(m_monitorIndex, errOut);
}

bool DxgiCapturer::initGdiFallback(int monitorIndex, std::string& errOut)
{
    MonitorEnumCtx ctx;
    ctx.targetIdx  = monitorIndex;
    ctx.currentIdx = 0;
    ctx.found      = false;
    std::memset(&ctx.rc, 0, sizeof(ctx.rc));

    EnumDisplayMonitors(nullptr, nullptr, monitorEnumProc, reinterpret_cast<LPARAM>(&ctx));
    if (!ctx.found)
    {
        ctx.rc.left   = 0;
        ctx.rc.top    = 0;
        ctx.rc.right  = GetSystemMetrics(SM_CXSCREEN);
        ctx.rc.bottom = GetSystemMetrics(SM_CYSCREEN);
    }

    m_monitorLeft = ctx.rc.left;
    m_monitorTop  = ctx.rc.top;
    m_monW        = static_cast<uint16_t>(ctx.rc.right - ctx.rc.left);
    m_monH        = static_cast<uint16_t>(ctx.rc.bottom - ctx.rc.top);
    if (m_monW == 0 || m_monH == 0)
    {
        errOut = "Invalid GDI screen dimensions";
        return false;
    }

    if (!resolveCropBounds(errOut))
        return false;

    m_screenDc = GetDC(nullptr);
    if (!m_screenDc)
    {
        errOut = "GetDC(nullptr) failed";
        return false;
    }

    m_memDc = CreateCompatibleDC(m_screenDc);
    if (!m_memDc)
    {
        errOut = "CreateCompatibleDC failed";
        return false;
    }

    BITMAPINFO bmi;
    std::memset(&bmi, 0, sizeof(bmi));
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = static_cast<LONG>(m_srcW);
    bmi.bmiHeader.biHeight      = -static_cast<LONG>(m_srcH); // Top-down DIB
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    m_dibBitmap = CreateDIBSection(m_memDc, &bmi, DIB_RGB_COLORS, &m_dibBits, nullptr, 0);
    if (!m_dibBitmap || !m_dibBits)
    {
        errOut = "CreateDIBSection failed";
        return false;
    }

    m_oldBitmap = SelectObject(m_memDc, m_dibBitmap);
    computeOutputDimensions();
    m_hasValidFrame = false;
    return true;
}

void DxgiCapturer::updateCursorShape(const DXGI_OUTDUPL_FRAME_INFO& info)
{
    if (info.PointerShapeBufferSize == 0)
        return;

    if (m_cursorShapeBuf.size() < info.PointerShapeBufferSize)
        m_cursorShapeBuf.resize(info.PointerShapeBufferSize);

    UINT reqSize = 0;
    HRESULT hr = m_dupl->GetFramePointerShape(
        info.PointerShapeBufferSize,
        m_cursorShapeBuf.data(),
        &reqSize,
        &m_cursorShapeInfo);

    if (SUCCEEDED(hr))
        m_hasCursorShape = true;
}

void DxgiCapturer::compositeCursor(uint32_t* bgraBuf, uint16_t w, uint16_t h)
{
    if (!m_cursorVisible || !m_hasCursorShape || m_cursorShapeBuf.empty())
        return;

    const int cw = static_cast<int>(m_cursorShapeInfo.Width);
    const int ch = (m_cursorShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                   ? static_cast<int>(m_cursorShapeInfo.Height / 2)
                   : static_cast<int>(m_cursorShapeInfo.Height);
    const int pitch = static_cast<int>(m_cursorShapeInfo.Pitch);

    if (cw <= 0 || ch <= 0 || pitch <= 0)
        return;

    for (int y = 0; y < ch; ++y)
    {
        int dy = m_cursorY + y;
        if (dy < 0 || dy >= static_cast<int>(h))
            continue;

        uint32_t* dstRow = bgraBuf + static_cast<size_t>(dy) * static_cast<size_t>(w);

        if (m_cursorShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
        {
            const uint8_t* andRow = m_cursorShapeBuf.data() + static_cast<size_t>(y) * static_cast<size_t>(pitch);
            const uint8_t* xorRow = m_cursorShapeBuf.data() + static_cast<size_t>(y + ch) * static_cast<size_t>(pitch);
            for (int x = 0; x < cw; ++x)
            {
                int dx = m_cursorX + x;
                if (dx < 0 || dx >= static_cast<int>(w))
                    continue;

                uint8_t mask = static_cast<uint8_t>(0x80u >> (x & 7));
                bool andBit = (andRow[x >> 3] & mask) != 0;
                bool xorBit = (xorRow[x >> 3] & mask) != 0;
                if (!andBit && !xorBit)
                    dstRow[dx] = 0xFF000000u;
                else if (!andBit && xorBit)
                    dstRow[dx] = 0xFFFFFFFFu;
                else if (andBit && xorBit)
                    dstRow[dx] = (dstRow[dx] ^ 0x00FFFFFFu) | 0xFF000000u;
            }
        }
        else if (m_cursorShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR)
        {
            const uint32_t* srcRow = reinterpret_cast<const uint32_t*>(
                m_cursorShapeBuf.data() + static_cast<size_t>(y) * static_cast<size_t>(pitch));
            for (int x = 0; x < cw; ++x)
            {
                int dx = m_cursorX + x;
                if (dx < 0 || dx >= static_cast<int>(w))
                    continue;

                uint32_t sp = srcRow[x];
                uint32_t a  = sp >> 24;
                if (a == 0)
                    continue;
                if (a == 255)
                {
                    dstRow[dx] = sp;
                }
                else
                {
                    uint32_t dp = dstRow[dx];
                    uint32_t invA = 255u - a;
                    uint32_t r = (((sp >> 16) & 0xFFu) * a + ((dp >> 16) & 0xFFu) * invA) / 255u;
                    uint32_t g = (((sp >> 8)  & 0xFFu) * a + ((dp >> 8)  & 0xFFu) * invA) / 255u;
                    uint32_t b = (( sp        & 0xFFu) * a + ( dp        & 0xFFu) * invA) / 255u;
                    dstRow[dx] = 0xFF000000u | (r << 16) | (g << 8) | b;
                }
            }
        }
        else if (m_cursorShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR)
        {
            const uint32_t* srcRow = reinterpret_cast<const uint32_t*>(
                m_cursorShapeBuf.data() + static_cast<size_t>(y) * static_cast<size_t>(pitch));
            for (int x = 0; x < cw; ++x)
            {
                int dx = m_cursorX + x;
                if (dx < 0 || dx >= static_cast<int>(w))
                    continue;

                uint32_t sp = srcRow[x];
                if (sp & 0xFF000000u)
                    dstRow[dx] = ((dstRow[dx] ^ sp) & 0x00FFFFFFu) | 0xFF000000u;
                else
                    dstRow[dx] = sp | 0xFF000000u;
            }
        }
    }
}

void DxgiCapturer::scaleSourceToOutput(const uint32_t* src, uint16_t srcW, uint16_t srcH,
                                       uint32_t* dst, uint16_t dstW, uint16_t dstH,
                                       const CaptureRect& srcDirty, CaptureRect& dstDirty)
{
    // Map dirty rectangle into output coordinates with 1-pixel safety margin
    uint16_t ox1 = static_cast<uint16_t>((static_cast<uint32_t>(srcDirty.x) * dstW) / srcW);
    uint16_t oy1 = static_cast<uint16_t>((static_cast<uint32_t>(srcDirty.y) * dstH) / srcH);
    uint16_t ox2 = static_cast<uint16_t>((static_cast<uint32_t>(srcDirty.x + srcDirty.w) * dstW + srcW - 1u) / srcW);
    uint16_t oy2 = static_cast<uint16_t>((static_cast<uint32_t>(srcDirty.y + srcDirty.h) * dstH + srcH - 1u) / srcH);
    if (ox1 > 0) ox1--;
    if (oy1 > 0) oy1--;
    if (ox2 < dstW) ox2++;
    if (oy2 < dstH) oy2++;
    if (ox2 > dstW) ox2 = dstW;
    if (oy2 > dstH) oy2 = dstH;

    dstDirty.x = ox1;
    dstDirty.y = oy1;
    dstDirty.w = static_cast<uint16_t>(ox2 - ox1);
    dstDirty.h = static_cast<uint16_t>(oy2 - oy1);

    // Fast 16.16 fixed-point bilinear downscale over the dirty region
    const uint32_t stepX = (static_cast<uint32_t>(srcW) << 16) / dstW;
    const uint32_t stepY = (static_cast<uint32_t>(srcH) << 16) / dstH;

    for (uint16_t y = oy1; y < oy2; ++y)
    {
        uint32_t syFixed = y * stepY;
        uint32_t sy0     = syFixed >> 16;
        uint32_t sy1     = (sy0 + 1u < srcH) ? (sy0 + 1u) : sy0;
        uint32_t fy      = (syFixed >> 8) & 0xFFu;
        uint32_t ify     = 256u - fy;

        const uint32_t* row0 = src + static_cast<size_t>(sy0) * srcW;
        const uint32_t* row1 = src + static_cast<size_t>(sy1) * srcW;
        uint32_t*       out  = dst + static_cast<size_t>(y) * dstW;

        uint32_t sxFixed = ox1 * stepX;
        for (uint16_t x = ox1; x < ox2; ++x)
        {
            uint32_t sx0 = sxFixed >> 16;
            uint32_t sx1 = (sx0 + 1u < srcW) ? (sx0 + 1u) : sx0;
            uint32_t fx  = (sxFixed >> 8) & 0xFFu;
            uint32_t ifx = 256u - fx;
            sxFixed += stepX;

            uint32_t p00 = row0[sx0];
            uint32_t p10 = row0[sx1];
            uint32_t p01 = row1[sx0];
            uint32_t p11 = row1[sx1];

            uint32_t w00 = (ifx * ify) >> 8;
            uint32_t w10 = (fx  * ify) >> 8;
            uint32_t w01 = (ifx * fy)  >> 8;
            uint32_t w11 = 256u - w00 - w10 - w01;

            uint32_t r = (((p00 >> 16) & 0xFFu) * w00 + ((p10 >> 16) & 0xFFu) * w10 +
                          ((p01 >> 16) & 0xFFu) * w01 + ((p11 >> 16) & 0xFFu) * w11) >> 8;
            uint32_t g = (((p00 >> 8)  & 0xFFu) * w00 + ((p10 >> 8)  & 0xFFu) * w10 +
                          ((p01 >> 8)  & 0xFFu) * w01 + ((p11 >> 8)  & 0xFFu) * w11) >> 8;
            uint32_t b = (( p00        & 0xFFu) * w00 + ( p10        & 0xFFu) * w10 +
                          ( p01        & 0xFFu) * w01 + ( p11        & 0xFFu) * w11) >> 8;

            out[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}

bool DxgiCapturer::captureFrame(uint32_t timeoutMs,
                                bool forceFull,
                                CapturedFrame& frameOut,
                                std::string& errOut)
{
    if (m_usingDxgi)
        return captureDxgi(timeoutMs, forceFull, frameOut, errOut);
    return captureGdi(forceFull, frameOut, errOut);
}

bool DxgiCapturer::captureDxgi(uint32_t timeoutMs,
                               bool forceFull,
                               CapturedFrame& frameOut,
                               std::string& errOut)
{
    frameOut.width   = m_outW;
    frameOut.height  = m_outH;
    frameOut.changed = false;
    frameOut.dirty   = {0, 0, 0, 0};

    Microsoft::WRL::ComPtr<IDXGIResource> desktopRes;
    DXGI_OUTDUPL_FRAME_INFO frameInfo;
    std::memset(&frameInfo, 0, sizeof(frameInfo));

    HRESULT hr = m_dupl->AcquireNextFrame(timeoutMs, &frameInfo, &desktopRes);
    if (hr == DXGI_ERROR_WAIT_TIMEOUT)
    {
        if (forceFull && m_hasValidFrame)
        {
            frameOut.pixels  = m_scaledBuf.empty() ? m_composedBuf.data() : m_scaledBuf.data();
            frameOut.changed = true;
            frameOut.dirty   = {0, 0, m_outW, m_outH};
        }
        return true;
    }

    if (hr == DXGI_ERROR_ACCESS_LOST || hr == DXGI_ERROR_INVALID_CALL)
    {
        // Desktop mode switched or UAC prompt triggered: recreate duplication
        std::string reinitErr;
        if (!reinitDxgi(reinitErr))
        {
            errOut = "DXGI access lost and reinit failed: " + reinitErr;
            return false;
        }
        frameOut.width  = m_outW;
        frameOut.height = m_outH;
        return true;
    }

    if (FAILED(hr))
    {
        errOut = "AcquireNextFrame failed: " + formatHresult(hr);
        return false;
    }

    // Track dirty bounding box in source coordinates
    CaptureRect srcDirty = {0, 0, 0, 0};
    bool dirtyValid = false;

    bool cursorMovedOrChanged = false;
    if (frameInfo.LastMouseUpdateTime.QuadPart != 0)
    {
        m_cursorVisible = (frameInfo.PointerPosition.Visible != FALSE);
        m_cursorX       = static_cast<int>(frameInfo.PointerPosition.Position.x) - static_cast<int>(m_cropX);
        m_cursorY       = static_cast<int>(frameInfo.PointerPosition.Position.y) - static_cast<int>(m_cropY);
        updateCursorShape(frameInfo);
        cursorMovedOrChanged = true;
    }

    bool surfaceUpdated = (frameInfo.LastPresentTime.QuadPart != 0) || !m_hasValidFrame;

    if (surfaceUpdated && desktopRes)
    {
        Microsoft::WRL::ComPtr<ID3D11Texture2D> desktopTex;
        hr = desktopRes.As(&desktopTex);
        if (SUCCEEDED(hr) && desktopTex)
        {
            const LONG cropL = static_cast<LONG>(m_cropX);
            const LONG cropT = static_cast<LONG>(m_cropY);
            const LONG cropR = static_cast<LONG>(m_cropX + m_srcW);
            const LONG cropB = static_cast<LONG>(m_cropY + m_srcH);
            bool hasMetadata = false;

            // Query DXGI dirty rectangles and intersect with the active crop window
            if (m_hasValidFrame && !forceFull && frameInfo.TotalMetadataBufferSize > 0)
            {
                if (m_metaBuf.size() < frameInfo.TotalMetadataBufferSize)
                    m_metaBuf.resize(frameInfo.TotalMetadataBufferSize);

                UINT moveBytes = 0;
                if (SUCCEEDED(m_dupl->GetFrameMoveRects(
                        static_cast<UINT>(m_metaBuf.size()),
                        reinterpret_cast<DXGI_OUTDUPL_MOVE_RECT*>(m_metaBuf.data()),
                        &moveBytes)))
                {
                    UINT moveCount = moveBytes / sizeof(DXGI_OUTDUPL_MOVE_RECT);
                    if (moveCount > 0)
                        hasMetadata = true;
                    const DXGI_OUTDUPL_MOVE_RECT* moves =
                        reinterpret_cast<const DXGI_OUTDUPL_MOVE_RECT*>(m_metaBuf.data());
                    for (UINT i = 0; i < moveCount; ++i)
                    {
                        LONG x1 = (std::max)(cropL, moves[i].DestinationRect.left);
                        LONG y1 = (std::max)(cropT, moves[i].DestinationRect.top);
                        LONG x2 = (std::min)(cropR, moves[i].DestinationRect.right);
                        LONG y2 = (std::min)(cropB, moves[i].DestinationRect.bottom);
                        if (x2 > x1 && y2 > y1)
                        {
                            expandRect(srcDirty, dirtyValid,
                                       static_cast<uint16_t>(x1 - cropL), static_cast<uint16_t>(y1 - cropT),
                                       static_cast<uint16_t>(x2 - x1), static_cast<uint16_t>(y2 - y1));
                        }
                    }
                }

                UINT dirtyBytes = 0;
                if (SUCCEEDED(m_dupl->GetFrameDirtyRects(
                        static_cast<UINT>(m_metaBuf.size()),
                        reinterpret_cast<RECT*>(m_metaBuf.data()),
                        &dirtyBytes)))
                {
                    UINT dirtyCount = dirtyBytes / sizeof(RECT);
                    if (dirtyCount > 0)
                        hasMetadata = true;
                    const RECT* rects = reinterpret_cast<const RECT*>(m_metaBuf.data());
                    for (UINT i = 0; i < dirtyCount; ++i)
                    {
                        LONG x1 = (std::max)(cropL, rects[i].left);
                        LONG y1 = (std::max)(cropT, rects[i].top);
                        LONG x2 = (std::min)(cropR, rects[i].right);
                        LONG y2 = (std::min)(cropB, rects[i].bottom);
                        if (x2 > x1 && y2 > y1)
                        {
                            expandRect(srcDirty, dirtyValid,
                                       static_cast<uint16_t>(x1 - cropL), static_cast<uint16_t>(y1 - cropT),
                                       static_cast<uint16_t>(x2 - x1), static_cast<uint16_t>(y2 - y1));
                        }
                    }
                }
            }

            if (!m_hasValidFrame || forceFull || (!dirtyValid && !hasMetadata))
            {
                srcDirty   = {0, 0, m_srcW, m_srcH};
                dirtyValid = true;
            }

            // Copy only the active crop sub-region from GPU desktop texture to staging texture
            if (dirtyValid)
            {
                if (isCropped())
                {
                    D3D11_BOX srcBox;
                    srcBox.left   = m_cropX;
                    srcBox.top    = m_cropY;
                    srcBox.front  = 0;
                    srcBox.right  = static_cast<UINT>(m_cropX + m_srcW);
                    srcBox.bottom = static_cast<UINT>(m_cropY + m_srcH);
                    srcBox.back   = 1;
                    m_context->CopySubresourceRegion(m_stagingTex.Get(), 0, 0, 0, 0,
                                                     desktopTex.Get(), 0, &srcBox);
                }
                else
                {
                    m_context->CopyResource(m_stagingTex.Get(), desktopTex.Get());
                }

                D3D11_MAPPED_SUBRESOURCE mapped;
                hr = m_context->Map(m_stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped);
                if (SUCCEEDED(hr))
                {
                    const uint8_t* srcBase = static_cast<const uint8_t*>(mapped.pData);
                    const size_t   rowBytes = static_cast<size_t>(srcDirty.w) * sizeof(uint32_t);

                    if (srcDirty.x == 0 && srcDirty.w == m_srcW &&
                        mapped.RowPitch == static_cast<UINT>(m_srcW * sizeof(uint32_t)))
                    {
                        size_t off = static_cast<size_t>(srcDirty.y) * m_srcW;
                        std::memcpy(m_desktopBuf.data() + off,
                                    srcBase + static_cast<size_t>(srcDirty.y) * mapped.RowPitch,
                                    static_cast<size_t>(srcDirty.h) * mapped.RowPitch);
                    }
                    else
                    {
                        for (uint16_t row = 0; row < srcDirty.h; ++row)
                        {
                            uint16_t y = static_cast<uint16_t>(srcDirty.y + row);
                            const uint8_t* s = srcBase + static_cast<size_t>(y) * mapped.RowPitch +
                                               static_cast<size_t>(srcDirty.x) * sizeof(uint32_t);
                            uint32_t* d = m_desktopBuf.data() + static_cast<size_t>(y) * m_srcW + srcDirty.x;
                            std::memcpy(d, s, rowBytes);
                        }
                    }

                    m_context->Unmap(m_stagingTex.Get(), 0);
                    m_hasValidFrame = true;
                }
            }
        }
    }

    m_dupl->ReleaseFrame();

    if (!m_hasValidFrame)
        return true;

    // Expand dirty rect to cover previous and current cursor bounds
    CaptureRect curCursorRect = {0, 0, 0, 0};
    bool curCursorRectValid = false;
    if (m_cursorVisible && m_hasCursorShape)
    {
        int cw = static_cast<int>(m_cursorShapeInfo.Width);
        int ch = (m_cursorShapeInfo.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME)
                 ? static_cast<int>(m_cursorShapeInfo.Height / 2)
                 : static_cast<int>(m_cursorShapeInfo.Height);
        int cx1 = (std::max)(0, m_cursorX);
        int cy1 = (std::max)(0, m_cursorY);
        int cx2 = (std::min)(static_cast<int>(m_srcW), m_cursorX + cw);
        int cy2 = (std::min)(static_cast<int>(m_srcH), m_cursorY + ch);
        if (cx2 > cx1 && cy2 > cy1)
        {
            curCursorRect = {
                static_cast<uint16_t>(cx1),
                static_cast<uint16_t>(cy1),
                static_cast<uint16_t>(cx2 - cx1),
                static_cast<uint16_t>(cy2 - cy1)
            };
            curCursorRectValid = true;
        }
    }

    if (cursorMovedOrChanged || dirtyValid)
    {
        if (m_prevCursorVisible)
            expandRect(srcDirty, dirtyValid, m_prevCursorRect.x, m_prevCursorRect.y, m_prevCursorRect.w, m_prevCursorRect.h);
        if (curCursorRectValid)
            expandRect(srcDirty, dirtyValid, curCursorRect.x, curCursorRect.y, curCursorRect.w, curCursorRect.h);
    }

    if (forceFull)
    {
        srcDirty   = {0, 0, m_srcW, m_srcH};
        dirtyValid = true;
    }

    if (!dirtyValid)
        return true;

    // Copy dirty region from clean desktop buffer to composed buffer and overlay cursor
    const size_t copyRowBytes = static_cast<size_t>(srcDirty.w) * sizeof(uint32_t);
    for (uint16_t row = 0; row < srcDirty.h; ++row)
    {
        size_t off = static_cast<size_t>(srcDirty.y + row) * m_srcW + srcDirty.x;
        std::memcpy(m_composedBuf.data() + off, m_desktopBuf.data() + off, copyRowBytes);
    }
    compositeCursor(m_composedBuf.data(), m_srcW, m_srcH);

    m_prevCursorVisible = curCursorRectValid;
    m_prevCursorRect    = curCursorRect;

    // Downscale if source desktop exceeds maxW x maxH
    if (!m_scaledBuf.empty())
    {
        CaptureRect dstDirty = {0, 0, 0, 0};
        scaleSourceToOutput(m_composedBuf.data(), m_srcW, m_srcH,
                            m_scaledBuf.data(), m_outW, m_outH,
                            srcDirty, dstDirty);
        frameOut.pixels  = m_scaledBuf.data();
        frameOut.dirty   = dstDirty;
    }
    else
    {
        frameOut.pixels  = m_composedBuf.data();
        frameOut.dirty   = srcDirty;
    }

    frameOut.width   = m_outW;
    frameOut.height  = m_outH;
    frameOut.changed = true;
    return true;
}

bool DxgiCapturer::diffAndCopyGdi(const uint32_t* src, CaptureRect& dirtyOut)
{
    uint16_t minX = m_srcW, minY = m_srcH, maxX = 0, maxY = 0;
    bool any = false;

    for (uint16_t y = 0; y < m_srcH; ++y)
    {
        const uint32_t* sRow = src + static_cast<size_t>(y) * m_srcW;
        uint32_t*       dRow = m_composedBuf.data() + static_cast<size_t>(y) * m_srcW;

        if (std::memcmp(sRow, dRow, static_cast<size_t>(m_srcW) * sizeof(uint32_t)) != 0)
        {
            uint16_t x1 = 0;
            while (x1 < m_srcW && sRow[x1] == dRow[x1])
                ++x1;
            uint16_t x2 = static_cast<uint16_t>(m_srcW - 1u);
            while (x2 > x1 && sRow[x2] == dRow[x2])
                --x2;

            std::memcpy(dRow + x1, sRow + x1, static_cast<size_t>(x2 - x1 + 1u) * sizeof(uint32_t));

            if (!any)
            {
                minX = x1; maxX = x2;
                minY = y;  maxY = y;
                any = true;
            }
            else
            {
                if (x1 < minX) minX = x1;
                if (x2 > maxX) maxX = x2;
                if (y  < minY) minY = y;
                if (y  > maxY) maxY = y;
            }
        }
    }

    if (!any)
        return false;

    dirtyOut.x = minX;
    dirtyOut.y = minY;
    dirtyOut.w = static_cast<uint16_t>(maxX - minX + 1u);
    dirtyOut.h = static_cast<uint16_t>(maxY - minY + 1u);
    return true;
}

bool DxgiCapturer::captureGdi(bool forceFull, CapturedFrame& frameOut, std::string& errOut)
{
    const int srcLeft = m_monitorLeft + static_cast<int>(m_cropX);
    const int srcTop  = m_monitorTop  + static_cast<int>(m_cropY);

    if (!BitBlt(m_memDc, 0, 0, m_srcW, m_srcH, m_screenDc, srcLeft, srcTop, SRCCOPY))
    {
        errOut = "GDI BitBlt failed";
        return false;
    }

    // Overlay Windows cursor onto the GDI bitmap
    CURSORINFO ci;
    ci.cbSize = sizeof(ci);
    if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING))
    {
        ICONINFO ii;
        if (GetIconInfo(ci.hCursor, &ii))
        {
            DrawIconEx(m_memDc,
                       ci.ptScreenPos.x - srcLeft - static_cast<int>(ii.xHotspot),
                       ci.ptScreenPos.y - srcTop  - static_cast<int>(ii.yHotspot),
                       ci.hCursor, 0, 0, 0, nullptr, DI_NORMAL);
            if (ii.hbmMask)  DeleteObject(ii.hbmMask);
            if (ii.hbmColor) DeleteObject(ii.hbmColor);
        }
    }

    const uint32_t* src = static_cast<const uint32_t*>(m_dibBits);
    CaptureRect srcDirty = {0, 0, m_srcW, m_srcH};
    bool changed = false;

    if (!m_hasValidFrame || forceFull)
    {
        std::memcpy(m_composedBuf.data(), src, static_cast<size_t>(m_srcW) * m_srcH * sizeof(uint32_t));
        m_hasValidFrame = true;
        changed = true;
    }
    else
    {
        changed = diffAndCopyGdi(src, srcDirty);
    }

    frameOut.width   = m_outW;
    frameOut.height  = m_outH;
    frameOut.changed = changed;
    if (!changed)
        return true;

    if (!m_scaledBuf.empty())
    {
        CaptureRect dstDirty = {0, 0, 0, 0};
        scaleSourceToOutput(m_composedBuf.data(), m_srcW, m_srcH,
                            m_scaledBuf.data(), m_outW, m_outH,
                            srcDirty, dstDirty);
        frameOut.pixels = m_scaledBuf.data();
        frameOut.dirty  = dstDirty;
    }
    else
    {
        frameOut.pixels = m_composedBuf.data();
        frameOut.dirty  = srcDirty;
    }
    return true;
}
