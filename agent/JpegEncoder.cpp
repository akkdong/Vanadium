// JpegEncoder.cpp
// Windows Imaging Component (WIC) in-memory Baseline JPEG encoder implementation.
//

#include "JpegEncoder.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {

static std::string formatHr(HRESULT hr)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "HRESULT 0x%08lX", static_cast<unsigned long>(hr));
    return std::string(buf);
}

// Lightweight in-memory IStream backed directly by a std::vector<uint8_t>
// to avoid per-frame HGLOBAL allocations and copies during WIC JPEG encoding.
class VectorOutputStream final : public IStream
{
public:
    explicit VectorOutputStream(std::vector<uint8_t>& buf)
        : m_refCount(1)
        , m_buf(buf)
        , m_pos(0)
    {
        m_buf.clear();
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv)
            return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_ISequentialStream || riid == IID_IStream)
        {
            *ppv = static_cast<IStream*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG c = static_cast<ULONG>(InterlockedDecrement(&m_refCount));
        if (c == 0)
            delete this;
        return c;
    }

    // ISequentialStream
    HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override
    {
        if (!pv)
            return STG_E_INVALIDPOINTER;
        size_t avail = (m_pos < m_buf.size()) ? (m_buf.size() - m_pos) : 0;
        ULONG toRead = (cb < avail) ? cb : static_cast<ULONG>(avail);
        if (toRead > 0)
        {
            std::memcpy(pv, m_buf.data() + m_pos, toRead);
            m_pos += toRead;
        }
        if (pcbRead)
            *pcbRead = toRead;
        return (toRead == cb) ? S_OK : S_FALSE;
    }

    HRESULT STDMETHODCALLTYPE Write(const void* pv, ULONG cb, ULONG* pcbWritten) override
    {
        if (!pv)
            return STG_E_INVALIDPOINTER;
        if (cb > 0)
        {
            size_t endPos = m_pos + cb;
            if (endPos > m_buf.size())
                m_buf.resize(endPos);
            std::memcpy(m_buf.data() + m_pos, pv, cb);
            m_pos = endPos;
        }
        if (pcbWritten)
            *pcbWritten = cb;
        return S_OK;
    }

    // IStream
    HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER dlibMove, DWORD dwOrigin, ULARGE_INTEGER* plibNewPosition) override
    {
        int64_t base = 0;
        if (dwOrigin == STREAM_SEEK_SET)
            base = 0;
        else if (dwOrigin == STREAM_SEEK_CUR)
            base = static_cast<int64_t>(m_pos);
        else if (dwOrigin == STREAM_SEEK_END)
            base = static_cast<int64_t>(m_buf.size());
        else
            return STG_E_INVALIDFUNCTION;

        int64_t next = base + dlibMove.QuadPart;
        if (next < 0)
            return STG_E_INVALIDFUNCTION;

        m_pos = static_cast<size_t>(next);
        if (plibNewPosition)
            plibNewPosition->QuadPart = static_cast<ULONGLONG>(m_pos);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER libNewSize) override
    {
        m_buf.resize(static_cast<size_t>(libNewSize.QuadPart));
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Commit(DWORD) override
    {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Revert() override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override
    {
        return E_NOTIMPL;
    }

    HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD) override
    {
        if (!pstatstg)
            return STG_E_INVALIDPOINTER;
        std::memset(pstatstg, 0, sizeof(STATSTG));
        pstatstg->type = STGTY_STREAM;
        pstatstg->cbSize.QuadPart = static_cast<ULONGLONG>(m_buf.size());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Clone(IStream**) override
    {
        return E_NOTIMPL;
    }

private:
    LONG                  m_refCount;
    std::vector<uint8_t>& m_buf;
    size_t                m_pos;
};

} // anonymous namespace

JpegEncoder::JpegEncoder()
    : m_comInit(false)
{
}

JpegEncoder::~JpegEncoder()
{
    shutdown();
}

bool JpegEncoder::init(std::string& errOut)
{
    shutdown();

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr))
    {
        m_comInit = true;
    }
    else if (hr != RPC_E_CHANGED_MODE)
    {
        errOut = "CoInitializeEx failed: " + formatHr(hr);
        return false;
    }

    hr = CoCreateInstance(
        CLSID_WICImagingFactory,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&m_factory));
    if (FAILED(hr))
    {
        errOut = "CoCreateInstance(WICImagingFactory) failed: " + formatHr(hr);
        shutdown();
        return false;
    }

    return true;
}

void JpegEncoder::shutdown()
{
    m_factory.Reset();
    m_bgr24Buf.clear();
    if (m_comInit)
    {
        CoUninitialize();
        m_comInit = false;
    }
}

bool JpegEncoder::encodeBgraRect(const uint32_t* fb,
                                 uint16_t fbWidth,
                                 uint16_t rx,
                                 uint16_t ry,
                                 uint16_t rw,
                                 uint16_t rh,
                                 int qualityPercent,
                                 bool use420,
                                 std::vector<uint8_t>& outJpeg,
                                 std::string& errOut)
{
    if (!m_factory || !fb || rw == 0 || rh == 0)
    {
        errOut = "Invalid JpegEncoder arguments or uninitialized factory";
        return false;
    }

    if (qualityPercent < 1)   qualityPercent = 1;
    if (qualityPercent > 100) qualityPercent = 100;

    if (outJpeg.capacity() < 65536)
        outJpeg.reserve(131072);

    Microsoft::WRL::ComPtr<IStream> stream;
    stream.Attach(new VectorOutputStream(outJpeg));

    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    HRESULT hr = m_factory->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &encoder);
    if (FAILED(hr))
    {
        errOut = "WIC CreateEncoder(JPEG) failed: " + formatHr(hr);
        return false;
    }

    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr))
    {
        errOut = "WIC Encoder::Initialize failed: " + formatHr(hr);
        return false;
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    Microsoft::WRL::ComPtr<IPropertyBag2> props;
    hr = encoder->CreateNewFrame(&frame, &props);
    if (FAILED(hr))
    {
        errOut = "WIC CreateNewFrame failed: " + formatHr(hr);
        return false;
    }

    // Configure JPEG quality and YCbCr subsampling (4:2:0 or 4:2:2)
    if (props)
    {
        PROPBAG2 opt[2];
        VARIANT  val[2];
        std::memset(opt, 0, sizeof(opt));
        VariantInit(&val[0]);
        VariantInit(&val[1]);

        opt[0].pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        val[0].vt       = VT_R4;
        val[0].fltVal   = static_cast<float>(qualityPercent) / 100.0f;

        opt[1].pstrName = const_cast<LPOLESTR>(L"JpegYCrCbSubsampling");
        val[1].vt       = VT_UI1;
        val[1].bVal     = use420 ? static_cast<BYTE>(WICJpegYCrCbSubsampling420)
                                 : static_cast<BYTE>(WICJpegYCrCbSubsampling422);

        // Ignore HRESULT on subsampling property for older Windows builds if unsupported
        hr = props->Write(2, opt, val);
        if (FAILED(hr))
            props->Write(1, &opt[0], &val[0]);

        VariantClear(&val[0]);
        VariantClear(&val[1]);
    }

    hr = frame->Initialize(props.Get());
    if (FAILED(hr))
    {
        errOut = "WIC Frame::Initialize failed: " + formatHr(hr);
        return false;
    }

    hr = frame->SetSize(rw, rh);
    if (FAILED(hr))
    {
        errOut = "WIC Frame::SetSize failed: " + formatHr(hr);
        return false;
    }

    // WIC JPEG encoder natively accepts 24bppBGR (3 bytes/pixel), not 32bppBGR.
    // Always inspect the negotiated output format returned by SetPixelFormat().
    WICPixelFormatGUID pixFmt = GUID_WICPixelFormat24bppBGR;
    hr = frame->SetPixelFormat(&pixFmt);
    if (FAILED(hr))
    {
        errOut = "WIC Frame::SetPixelFormat failed: " + formatHr(hr);
        return false;
    }

    const bool wantRgbOrder = (IsEqualGUID(pixFmt, GUID_WICPixelFormat24bppRGB) != FALSE);
    const size_t strideBytes = (static_cast<size_t>(rw) * 3u + 3u) & ~static_cast<size_t>(3u);
    const size_t totalBytes  = strideBytes * static_cast<size_t>(rh);
    if (m_bgr24Buf.size() < totalBytes)
        m_bgr24Buf.resize(totalBytes);

    // Pack little-endian BGRA (0xAARRGGBB) source pixels into 24-bit BGR (or RGB) scanlines
    for (uint16_t y = 0; y < rh; ++y)
    {
        const uint32_t* srcRow = fb + static_cast<size_t>(ry + y) * fbWidth + rx;
        uint8_t* dst = m_bgr24Buf.data() + static_cast<size_t>(y) * strideBytes;

        if (!wantRgbOrder)
        {
            for (uint16_t x = 0; x < rw; ++x)
            {
                uint32_t p = srcRow[x];
                dst[0] = static_cast<uint8_t>(p & 0xFFu);         // B
                dst[1] = static_cast<uint8_t>((p >> 8) & 0xFFu);  // G
                dst[2] = static_cast<uint8_t>((p >> 16) & 0xFFu); // R
                dst += 3;
            }
        }
        else
        {
            for (uint16_t x = 0; x < rw; ++x)
            {
                uint32_t p = srcRow[x];
                dst[0] = static_cast<uint8_t>((p >> 16) & 0xFFu); // R
                dst[1] = static_cast<uint8_t>((p >> 8) & 0xFFu);  // G
                dst[2] = static_cast<uint8_t>(p & 0xFFu);         // B
                dst += 3;
            }
        }
    }

    hr = frame->WritePixels(rh,
                            static_cast<UINT>(strideBytes),
                            static_cast<UINT>(totalBytes),
                            m_bgr24Buf.data());
    if (FAILED(hr))
    {
        errOut = "WIC Frame::WritePixels failed: " + formatHr(hr);
        return false;
    }

    hr = frame->Commit();
    if (FAILED(hr))
    {
        errOut = "WIC Frame::Commit failed: " + formatHr(hr);
        return false;
    }

    hr = encoder->Commit();
    if (FAILED(hr))
    {
        errOut = "WIC Encoder::Commit failed: " + formatHr(hr);
        return false;
    }

    return true;
}
