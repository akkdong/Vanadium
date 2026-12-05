// JpegEncoder.h
// Zero-dependency Windows Imaging Component (WIC) in-memory Baseline JPEG encoder.
// Produces standard Baseline DCT (SOF0) JPEG streams compatible with TJpgDec on Zynq.
//

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

class JpegEncoder
{
public:
    JpegEncoder();
    ~JpegEncoder();

    JpegEncoder(const JpegEncoder&) = delete;
    JpegEncoder& operator=(const JpegEncoder&) = delete;

    // Initialize COM (MTA/STA tolerant) and WIC imaging factory for this thread.
    bool init(std::string& errOut);
    void shutdown();

    // Encode a sub-rectangle from a little-endian BGRA/BGRX framebuffer into JPEG bytes.
    // qualityPercent: 1..100 (recommended 75..85).
    // use420: true selects YCbCr 4:2:0 (fastest TJpgDec decode), false selects 4:2:2.
    bool encodeBgraRect(const uint32_t* fb,
                        uint16_t fbWidth,
                        uint16_t rx,
                        uint16_t ry,
                        uint16_t rw,
                        uint16_t rh,
                        int qualityPercent,
                        bool use420,
                        std::vector<uint8_t>& outJpeg,
                        std::string& errOut);

private:
    bool m_comInit;
    Microsoft::WRL::ComPtr<IWICImagingFactory> m_factory;
    std::vector<uint8_t> m_bgr24Buf;
};
