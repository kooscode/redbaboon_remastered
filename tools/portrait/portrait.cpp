// The loading screen's portrait of Captain "Red" Baboon, made at build time (docs/design.md §8): either the procedural
// painting (painting.cpp) or, when the build is given one, an image of your own (assets/portrait.png), cropped to a
// square from its middle and scaled to 512 x 512. It writes the picture as a header the game includes (luma at
// 512 x 512; chroma and the sitter's matte, the alpha the loading screen blends it with, at 256 x 256) and, for looking
// at, PNGs: the full-colour picture and the way the game shows it (R5G6B5, ordered dither).
//
// An image's matte comes from its alpha channel when it has one; otherwise its dark background is keyed out (what is
// darker than about 4 % goes clear, fading in up to about 12 %), so a portrait on a near-black background needs no
// alpha.
//
// Usage: portrait OUT_HEADER PNG_DIR [SOURCE.png]. PORTRAIT_CLAY=1 or PORTRAIT_MATERIALS=1 in the environment paint
// the procedural portrait's forms in grey or its materials in flat colours, for checking.
#include "painting.h"
#include "png_read.h"
#include "raster.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <string>
#include <vector>

namespace {

using portrait::Picture;
using portrait::SIZE;

float Smoothstep(float edge0, float edge1, float x)
{
    float t = Clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float Luma(const Vec3& c)
{
    return 0.299f * c.x + 0.587f * c.y + 0.114f * c.z;
}

// --- An image of your own

// The darkness keyed out of an image without alpha: clear below KEY_LOW, solid above KEY_HIGH (of full brightness).
constexpr float KEY_LOW = 0.04f;
constexpr float KEY_HIGH = 0.12f;

// Crops the largest centred square out of `image` and averages it down (or samples it up) to SIZE x SIZE.
bool ConvertImage(const char* path, Picture& picture)
{
    portrait::RgbaImage image;
    std::string error;
    if (!portrait::ReadPng(path, image, error)) {
        fprintf(stderr, "portrait: %s: %s\n", path, error.c_str());
        return false;
    }
    int side = std::min(image.width, image.height);
    int left = (image.width - side) / 2;
    int top = (image.height - side) / 2;
    picture.colour.assign(static_cast<size_t>(SIZE) * SIZE, Vec3());
    picture.alpha.assign(static_cast<size_t>(SIZE) * SIZE, 0.0f);
    float scale = static_cast<float>(side) / SIZE;
    int span = std::max(1, static_cast<int>(ceilf(scale)));
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            Vec3 sum;
            float alpha = 0.0f;
            int count = 0;
            for (int dy = 0; dy < span; dy++) {
                for (int dx = 0; dx < span; dx++) {
                    int sx = left + std::min(side - 1, static_cast<int>(static_cast<float>(x) * scale) + dx);
                    int sy = top + std::min(side - 1, static_cast<int>(static_cast<float>(y) * scale) + dy);
                    const uint8_t* p = &image.pixels[(static_cast<size_t>(sy) * image.width + sx) * 4];
                    Vec3 c(p[0] / 255.0f, p[1] / 255.0f, p[2] / 255.0f);
                    sum += c;
                    if (image.hasAlpha)
                        alpha += p[3] / 255.0f;
                    else
                        alpha += Smoothstep(KEY_LOW, KEY_HIGH, std::max(c.x, std::max(c.y, c.z)));
                    count++;
                }
            }
            size_t at = static_cast<size_t>(y) * SIZE + x;
            picture.colour[at] = sum / static_cast<float>(count);
            picture.alpha[at] = alpha / static_cast<float>(count);
        }
    }
    printf("portrait: %s, %d x %d%s\n", path, image.width, image.height,
           image.hasAlpha ? ", its alpha as the matte" : ", its dark background keyed out");
    return true;
}

// --- Output

constexpr int BAYER[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};

uint8_t Quantise(float value, int bits, int x, int y)
{
    float levels = static_cast<float>((1 << bits) - 1);
    float threshold = (static_cast<float>(BAYER[y & 3][x & 3]) + 0.5f) / 16.0f - 0.5f;
    float q = Clamp(floorf(Clamp(value, 0.0f, 1.0f) * levels + 0.5f + threshold), 0.0f, levels);
    return static_cast<uint8_t>(q / levels * 255.0f + 0.5f);
}

void WritePngs(const Picture& picture, const std::string& folder)
{
    std::vector<uint8_t> full(static_cast<size_t>(SIZE) * SIZE * 3);
    std::vector<uint8_t> dithered(full.size());
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            const Vec3& c = picture.colour[static_cast<size_t>(y) * SIZE + x];
            uint8_t* f = &full[(static_cast<size_t>(y) * SIZE + x) * 3];
            uint8_t* d = &dithered[(static_cast<size_t>(y) * SIZE + x) * 3];
            f[0] = static_cast<uint8_t>(Clamp(c.x, 0.0f, 1.0f) * 255.0f + 0.5f);
            f[1] = static_cast<uint8_t>(Clamp(c.y, 0.0f, 1.0f) * 255.0f + 0.5f);
            f[2] = static_cast<uint8_t>(Clamp(c.z, 0.0f, 1.0f) * 255.0f + 0.5f);
            d[0] = Quantise(c.x, 5, x, y);
            d[1] = Quantise(c.y, 6, x, y);
            d[2] = Quantise(c.z, 5, x, y);
        }
    }
    preview::WritePng((folder + "/portrait.png").c_str(), SIZE, SIZE, full.data(), 3);
    preview::WritePng((folder + "/portrait_16bit.png").c_str(), SIZE, SIZE, dithered.data(), 3);
}

// The matte at half size (0..255): the picture's alpha averaged, softened over a few pixels and faded to zero at the
// picture's border.
std::vector<uint8_t> Matte(const Picture& picture)
{
    constexpr int HALF = SIZE / 2;
    std::vector<float> half(static_cast<size_t>(HALF) * HALF);
    for (int y = 0; y < HALF; y++) {
        for (int x = 0; x < HALF; x++) {
            float sum = 0.0f;
            for (int k = 0; k < 4; k++)
                sum += picture.alpha[static_cast<size_t>(y * 2 + (k >> 1)) * SIZE + x * 2 + (k & 1)];
            half[static_cast<size_t>(y) * HALF + x] = sum * 0.25f;
        }
    }
    constexpr int RADIUS = 2;
    std::vector<uint8_t> matte(half.size());
    for (int y = 0; y < HALF; y++) {
        for (int x = 0; x < HALF; x++) {
            float sum = 0.0f;
            float weight = 0.0f;
            for (int dy = -RADIUS; dy <= RADIUS; dy++) {
                for (int dx = -RADIUS; dx <= RADIUS; dx++) {
                    int sx = std::clamp(x + dx, 0, HALF - 1);
                    int sy = std::clamp(y + dy, 0, HALF - 1);
                    float k = 1.0f / (1.0f + static_cast<float>(dx * dx + dy * dy));
                    sum += half[static_cast<size_t>(sy) * HALF + sx] * k;
                    weight += k;
                }
            }
            float u = (static_cast<float>(x) + 0.5f) / HALF - 0.5f;
            float v = (static_cast<float>(y) + 0.5f) / HALF - 0.5f;
            float border = Smoothstep(0.0f, 0.08f, std::min(0.5f - fabsf(u), 0.5f - fabsf(v)));
            float value = Clamp(sum / weight * border, 0.0f, 1.0f);
            matte[static_cast<size_t>(y) * HALF + x] = static_cast<uint8_t>(value * 255.0f + 0.5f);
        }
    }
    return matte;
}

void WriteArray(FILE* file, const std::vector<uint8_t>& values)
{
    for (size_t i = 0; i < values.size(); i++)
        fprintf(file, "%d,%s", values[i], (i % 32) == 31 ? "\n" : "");
}

bool WriteHeader(const Picture& picture, const char* path, const char* source)
{
    FILE* file = fopen(path, "w");
    if (file == nullptr)
        return false;
    fprintf(file, "// Generated by tools/portrait (the Makefile runs it) from %s: the loading screen's portrait.\n",
            source);
    fprintf(file, "#pragma once\n\n#include <stdint.h>\n\nconstexpr int PORTRAIT_SIZE = %d;\n\n", SIZE);
    std::vector<uint8_t> luma(static_cast<size_t>(SIZE) * SIZE);
    for (size_t i = 0; i < luma.size(); i++)
        luma[i] = static_cast<uint8_t>(Clamp(Luma(picture.colour[i]), 0.0f, 1.0f) * 255.0f + 0.5f);
    fprintf(file, "// Luma, PORTRAIT_SIZE x PORTRAIT_SIZE.\nconstexpr uint8_t PORTRAIT_LUMA[] = {\n");
    WriteArray(file, luma);
    fprintf(file, "};\n\n");
    const char* names[2] = {"PORTRAIT_BLUE_DIFFERENCE", "PORTRAIT_RED_DIFFERENCE"};
    int half = SIZE / 2;
    for (int channel = 0; channel < 2; channel++) {
        std::vector<uint8_t> chroma(static_cast<size_t>(half) * half);
        for (int i = 0; i < half * half; i++) {
            int x = (i % half) * 2;
            int y = (i / half) * 2;
            float sum = 0.0f;
            for (int k = 0; k < 4; k++) {
                const Vec3& c = picture.colour[static_cast<size_t>(y + (k >> 1)) * SIZE + x + (k & 1)];
                float l = Luma(c);
                sum += channel == 0 ? (c.z - l) * 0.564f : (c.x - l) * 0.713f;
            }
            float value = Clamp(sum * 0.25f + 0.5f, 0.0f, 1.0f);
            chroma[static_cast<size_t>(i)] = static_cast<uint8_t>(value * 255.0f + 0.5f);
        }
        fprintf(file, "// %s, (PORTRAIT_SIZE / 2) squared, 128 = none.\nconstexpr uint8_t %s[] = {\n",
                channel == 0 ? "Cb" : "Cr", names[channel]);
        WriteArray(file, chroma);
        fprintf(file, "};\n\n");
    }
    fprintf(file, "// The sitter's matte (alpha), (PORTRAIT_SIZE / 2) squared.\n");
    fprintf(file, "constexpr uint8_t PORTRAIT_MATTE[] = {\n");
    WriteArray(file, Matte(picture));
    fprintf(file, "};\n");
    fclose(file);
    return true;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4) {
        fprintf(stderr, "usage: portrait OUT_HEADER PNG_DIR [SOURCE.png]\n");
        return 2;
    }
    Picture picture;
    const char* source = "the procedural painting";
    if (argc == 4) {
        if (!ConvertImage(argv[3], picture))
            return 1;
        source = strrchr(argv[3], '/') != nullptr ? strrchr(argv[3], '/') + 1 : argv[3];
    } else {
        portrait::PaintMode mode = portrait::PaintMode::FINISHED;
        if (getenv("PORTRAIT_CLAY") != nullptr)
            mode = portrait::PaintMode::CLAY;
        if (getenv("PORTRAIT_MATERIALS") != nullptr)
            mode = portrait::PaintMode::MATERIALS;
        picture = portrait::Paint(mode);
    }
    WritePngs(picture, argv[2]);
    if (!WriteHeader(picture, argv[1], source)) {
        fprintf(stderr, "portrait: cannot write %s\n", argv[1]);
        return 1;
    }
    return 0;
}
