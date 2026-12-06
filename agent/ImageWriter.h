// ImageWriter.h
// Saves little-endian XRGB8888 framebuffers to .png, .bmp, .jpg/.jpeg, or .raw/.bin files.
//

#pragma once

#include <cstdint>
#include <string>

class ImageWriter
{
public:
    // Save a top-down little-endian XRGB8888 framebuffer to filePath.
    // Format is selected by file extension: .png (default), .bmp, .jpg/.jpeg, or .raw/.bin.
    static bool saveXrgb8888(const std::string& filePath,
                             const uint32_t* pixels,
                             uint16_t width,
                             uint16_t height,
                             std::string& errOut);
};
