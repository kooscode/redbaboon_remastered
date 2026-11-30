// A small PNG reader for the portrait tool (no libraries): 8- and 16-bit greyscale, grey with alpha, RGB, RGBA and
// palette images (with a tRNS chunk's transparency), not interlaced. 16-bit samples keep their high byte.
#pragma once

#include <stdint.h>

#include <string>
#include <vector>

namespace portrait {

struct RgbaImage {
    int width = 0;
    int height = 0;
    bool hasAlpha = false;        // the file carried transparency (an alpha channel or tRNS)
    std::vector<uint8_t> pixels;  // R, G, B, A per pixel, rows top to bottom
};

// Reads `path` into `image`; on failure returns false and says why in `error`.
bool ReadPng(const char* path, RgbaImage& image, std::string& error);

} // namespace portrait
