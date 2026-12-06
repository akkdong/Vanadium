// ImageWriter.cpp
// Saves little-endian XRGB8888 framebuffers to PNG/JPEG (via Windows WIC), BMP, or RAW.
//

#include "ImageWriter.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <vector>

namespace {

static std::string toLowerExt(const std::string& path)
{
    size_t dot = path.find_last_of('.');
    size_t sep = path.find_last_of("\\/");
    if (dot == std::string::npos || (sep != std::string::npos && dot < sep))
        return std::string();

    std::string ext = path.substr(dot);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

static std::wstring utf8ToWide(const std::string& s)
{
    if (s.empty())
        return std::wstring();
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (needed <= 1)
    {
        // Fallback to active ANSI code page if not valid UTF-8
        needed = MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, nullptr, 0);
        if (needed <= 1)
            return std::wstring();
        std::wstring out(static_cast<size_t>(needed - 1), L'\0');
        MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, &out[0], needed);
        return out;
    }
    std::wstring out(static_cast<size_t>(needed - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], needed);
    return out;
}

static std::string formatHr(HRESULT hr)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "HRESULT 0x%08lX", static_cast<unsigned long>(hr));
    return std::string(buf);
}

static void packXrgbTo24bpp(const uint32_t* pixels,
                            uint16_t width,
                            uint16_t height,
                            bool rgbOrder,
                            size_t& strideOut,
                            std::vector<uint8_t>& bufOut)
{
    strideOut = (static_cast<size_t>(width) * 3u + 3u) & ~static_cast<size_t>(3u);
    bufOut.assign(strideOut * static_cast<size_t>(height), 0u);

    for (uint16_t y = 0; y < height; ++y)
    {
        const uint32_t* srcRow = pixels + static_cast<size_t>(y) * width;
        uint8_t* dst = bufOut.data() + static_cast<size_t>(y) * strideOut;
        if (!rgbOrder)
        {
            for (uint16_t x = 0; x < width; ++x)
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
            for (uint16_t x = 0; x < width; ++x)
            {
                uint32_t p = srcRow[x];
                dst[0] = static_cast<uint8_t>((p >> 16) & 0xFFu); // R
                dst[1] = static_cast<uint8_t>((p >> 8) & 0xFFu);  // G
                dst[2] = static_cast<uint8_t>(p & 0xFFu);         // B
                dst += 3;
            }
        }
    }
}

static bool saveRawFile(const std::string& path,
                        const uint32_t* pixels,
                        uint16_t width,
                        uint16_t height,
                        std::string& errOut)
{
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs)
    {
        errOut = "Failed to open output file '" + path + "' for writing";
        return false;
    }

    const size_t totalBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * sizeof(uint32_t);
    ofs.write(reinterpret_cast<const char*>(pixels), static_cast<std::streamsize>(totalBytes));
    if (!ofs.good())
    {
        errOut = "Failed writing raw framebuffer bytes to '" + path + "'";
        return false;
    }
    return true;
}

static bool saveBmpFile(const std::string& path,
                        const uint32_t* pixels,
                        uint16_t width,
                        uint16_t height,
                        std::string& errOut)
{
    size_t stride = 0;
    std::vector<uint8_t> bgr24;
    packXrgbTo24bpp(pixels, width, height, false, stride, bgr24);

    BITMAPFILEHEADER bfh;
    BITMAPINFOHEADER bih;
    std::memset(&bfh, 0, sizeof(bfh));
    std::memset(&bih, 0, sizeof(bih));

    const DWORD imgSize = static_cast<DWORD>(bgr24.size());
    bfh.bfType    = 0x4D42u; // "BM"
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize    = bfh.bfOffBits + imgSize;

    bih.biSize        = sizeof(BITMAPINFOHEADER);
    bih.biWidth       = static_cast<LONG>(width);
    bih.biHeight      = -static_cast<LONG>(height); // Top-down DIB
    bih.biPlanes      = 1;
    bih.biBitCount    = 24;
    bih.biCompression = BI_RGB;
    bih.biSizeImage   = imgSize;

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs)
    {
        errOut = "Failed to open output file '" + path + "' for writing";
        return false;
    }

    ofs.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    ofs.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    ofs.write(reinterpret_cast<const char*>(bgr24.data()), static_cast<std::streamsize>(bgr24.size()));
    if (!ofs.good())
    {
        errOut = "Failed writing BMP data to '" + path + "'";
        return false;
    }
    return true;
}

static bool saveWicFile(const std::string& path,
                        const GUID& containerFormat,
                        bool setJpegQuality,
                        const uint32_t* pixels,
                        uint16_t width,
                        uint16_t height,
                        std::string& errOut)
{
    bool comInit = false;
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (SUCCEEDED(hr))
        comInit = true;
    else if (hr != RPC_E_CHANGED_MODE)
    {
        errOut = "CoInitializeEx failed: " + formatHr(hr);
        return false;
    }

    bool ok = false;
    do
    {
        Microsoft::WRL::ComPtr<IWICImagingFactory> factory;
        hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (FAILED(hr))
        {
            errOut = "CoCreateInstance(WICImagingFactory) failed: " + formatHr(hr);
            break;
        }

        Microsoft::WRL::ComPtr<IWICStream> stream;
        hr = factory->CreateStream(&stream);
        if (FAILED(hr))
        {
            errOut = "WIC CreateStream failed: " + formatHr(hr);
            break;
        }

        std::wstring wpath = utf8ToWide(path);
        hr = stream->InitializeFromFilename(wpath.c_str(), GENERIC_WRITE);
        if (FAILED(hr))
        {
            errOut = "Failed to open output file '" + path + "': " + formatHr(hr);
            break;
        }

        Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
        hr = factory->CreateEncoder(containerFormat, nullptr, &encoder);
        if (FAILED(hr))
        {
            errOut = "WIC CreateEncoder failed: " + formatHr(hr);
            break;
        }

        hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
        if (FAILED(hr))
        {
            errOut = "WIC Encoder::Initialize failed: " + formatHr(hr);
            break;
        }

        Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
        Microsoft::WRL::ComPtr<IPropertyBag2> props;
        hr = encoder->CreateNewFrame(&frame, &props);
        if (FAILED(hr))
        {
            errOut = "WIC CreateNewFrame failed: " + formatHr(hr);
            break;
        }

        if (setJpegQuality && props)
        {
            PROPBAG2 opt;
            VARIANT  val;
            std::memset(&opt, 0, sizeof(opt));
            VariantInit(&val);
            opt.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
            val.vt       = VT_R4;
            val.fltVal   = 0.90f;
            props->Write(1, &opt, &val);
            VariantClear(&val);
        }

        hr = frame->Initialize(props.Get());
        if (FAILED(hr))
        {
            errOut = "WIC Frame::Initialize failed: " + formatHr(hr);
            break;
        }

        hr = frame->SetSize(width, height);
        if (FAILED(hr))
        {
            errOut = "WIC Frame::SetSize failed: " + formatHr(hr);
            break;
        }

        WICPixelFormatGUID pixFmt = GUID_WICPixelFormat24bppBGR;
        hr = frame->SetPixelFormat(&pixFmt);
        if (FAILED(hr))
        {
            errOut = "WIC Frame::SetPixelFormat failed: " + formatHr(hr);
            break;
        }

        const bool wantRgb = (IsEqualGUID(pixFmt, GUID_WICPixelFormat24bppRGB) != FALSE);
        size_t stride = 0;
        std::vector<uint8_t> packed;
        packXrgbTo24bpp(pixels, width, height, wantRgb, stride, packed);

        hr = frame->WritePixels(height,
                                static_cast<UINT>(stride),
                                static_cast<UINT>(packed.size()),
                                packed.data());
        if (FAILED(hr))
        {
            errOut = "WIC Frame::WritePixels failed: " + formatHr(hr);
            break;
        }

        hr = frame->Commit();
        if (FAILED(hr))
        {
            errOut = "WIC Frame::Commit failed: " + formatHr(hr);
            break;
        }

        hr = encoder->Commit();
        if (FAILED(hr))
        {
            errOut = "WIC Encoder::Commit failed: " + formatHr(hr);
            break;
        }

        ok = true;
    } while (false);

    if (comInit)
        CoUninitialize();

    return ok;
}

} // anonymous namespace

bool ImageWriter::saveXrgb8888(const std::string& filePath,
                               const uint32_t* pixels,
                               uint16_t width,
                               uint16_t height,
                               std::string& errOut)
{
    if (filePath.empty() || !pixels || width == 0 || height == 0)
    {
        errOut = "Invalid arguments for ImageWriter::saveXrgb8888";
        return false;
    }

    std::string ext = toLowerExt(filePath);
    if (ext == ".raw" || ext == ".bin")
        return saveRawFile(filePath, pixels, width, height, errOut);

    if (ext == ".bmp")
        return saveBmpFile(filePath, pixels, width, height, errOut);

    if (ext == ".jpg" || ext == ".jpeg")
        return saveWicFile(filePath, GUID_ContainerFormatJpeg, true, pixels, width, height, errOut);

    if (ext == ".png" || ext.empty())
        return saveWicFile(filePath, GUID_ContainerFormatPng, false, pixels, width, height, errOut);

    errOut = "Unsupported output extension '" + ext + "' (supported: .png, .bmp, .jpg, .raw)";
    return false;
}
