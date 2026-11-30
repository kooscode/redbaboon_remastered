// The overlay's art-deco font, drawn from strokes (font_deco.h). Each glyph is a path in font units (x 0..6 to the
// right, y 0..8 down, the baseline at 7.4) of straight lines, elliptical arcs and dots. A stroke is thick where it
// runs up and down and a hairline where it runs across, as deco lettering is, so curves swell and thin by
// themselves. Coverage is sampled 4 times a pixel.
#include "render/font_deco.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <vector>

namespace render {

namespace {

// Stroke widths in font units: running up and down, running across, and a dot's diameter.
constexpr float THICK = 1.3f;
constexpr float THIN = 0.42f;
constexpr float DOT = 1.3f;
// Arcs are drawn as this many straight pieces per full turn.
constexpr int ARC_PIECES = 48;

struct GlyphPath {
    char code;
    const char* path;
};

// The paths: M x y (move), L x y (line to), A cx cy rx ry from to (arc, angles in degrees, 0 = right, 90 = down; the
// pen moves to its start and ends at its end), D x y (dot).
constexpr GlyphPath GLYPHS[] = {
    {'A', "M 0.6 7.4 L 3 0.6 L 5.4 7.4 M 1.65 5.2 L 4.35 5.2"},
    {'B', "M 0.6 7.4 L 0.6 0.6 L 3.6 0.6 A 3.6 2.3 1.6 1.7 -90 90 L 0.6 4.0 M 0.6 4.0 L 3.8 4.0 "
          "A 3.8 5.7 1.6 1.7 -90 90 L 0.6 7.4"},
    {'C', "A 3.1 4 2.4 3.4 -40 -320"},
    {'D', "M 0.6 0.6 L 0.6 7.4 M 0.6 0.6 L 2.2 0.6 A 2.2 4 3.2 3.4 -90 90 L 0.6 7.4"},
    {'E', "M 5.3 0.6 L 0.6 0.6 L 0.6 7.4 L 5.3 7.4 M 0.6 4.1 L 3.6 4.1"},
    {'F', "M 5.3 0.6 L 0.6 0.6 L 0.6 7.4 M 0.6 4.1 L 3.6 4.1"},
    {'G', "A 3.1 4 2.4 3.4 -40 -360 M 5.5 4 L 3.3 4 M 5.5 4 L 5.5 7.2"},
    {'H', "M 0.6 0.6 L 0.6 7.4 M 5.4 0.6 L 5.4 7.4 M 0.6 4.4 L 5.4 4.4"},
    {'I', "M 3 0.6 L 3 7.4 M 1.6 0.6 L 4.4 0.6 M 1.6 7.4 L 4.4 7.4"},
    {'J', "M 5.2 0.6 L 5.2 5.2 A 3 5.2 2.2 2.2 0 180"},
    {'K', "M 0.6 0.6 L 0.6 7.4 M 5.3 0.6 L 0.6 4.6 M 2.1 3.4 L 5.4 7.4"},
    {'L', "M 0.6 0.6 L 0.6 7.4 L 5.2 7.4"},
    {'M', "M 0.6 7.4 L 0.6 0.6 L 3 5.8 L 5.4 0.6 L 5.4 7.4"},
    {'N', "M 0.6 7.4 L 0.6 0.6 L 5.4 7.4 L 5.4 0.6"},
    {'O', "A 3 4 2.4 3.4 0 360"},
    {'P', "M 0.6 7.4 L 0.6 0.6 L 3.5 0.6 A 3.5 2.5 1.9 1.9 -90 90 L 0.6 4.4"},
    {'Q', "A 3 4 2.4 3.4 0 360 M 3.5 5.6 L 5.6 7.6"},
    {'R', "M 0.6 7.4 L 0.6 0.6 L 3.5 0.6 A 3.5 2.5 1.9 1.9 -90 90 L 0.6 4.4 M 3.0 4.4 L 5.4 7.4"},
    {'S', "A 3 2.35 2.25 1.75 -25 -270 A 3 5.65 2.4 1.75 -90 155"},
    {'T', "M 0.4 0.6 L 5.6 0.6 M 3 0.6 L 3 7.4"},
    {'U', "M 0.6 0.6 L 0.6 5 A 3 5 2.4 2.4 180 0 L 5.4 0.6"},
    {'V', "M 0.5 0.6 L 3 7.4 L 5.5 0.6"},
    {'W', "M 0.3 0.6 L 1.6 7.4 L 3 2.8 L 4.4 7.4 L 5.7 0.6"},
    {'X', "M 0.6 0.6 L 5.4 7.4 M 5.4 0.6 L 0.6 7.4"},
    {'Y', "M 0.5 0.6 L 3 4.3 L 5.5 0.6 M 3 4.3 L 3 7.4"},
    {'Z', "M 0.7 0.6 L 5.3 0.6 L 0.7 7.4 L 5.3 7.4"},
    {'0', "A 3 4 2.3 3.4 0 360 M 4.5 1.8 L 1.5 6.2"},
    {'1', "M 1.4 2.0 L 3.2 0.6 L 3.2 7.4 M 1.6 7.4 L 4.8 7.4"},
    {'2', "A 3 2.6 2.3 2.0 160 380 L 0.6 7.4 L 5.4 7.4"},
    {'3', "A 3 2.3 2.2 1.7 200 450 A 3 5.7 2.4 1.7 270 520"},
    {'4', "M 4.0 7.4 L 4.0 0.6 L 0.5 5.4 L 5.6 5.4"},
    {'5', "M 5.2 0.6 L 1.1 0.6 L 0.9 3.7 A 3 5.3 2.4 2.1 220 520"},
    {'6', "A 3 5.3 2.4 2.1 0 360 M 0.6 5.3 L 0.9 3.0 A 3.5 3.0 2.6 2.4 180 290"},
    {'7', "M 0.6 0.6 L 5.4 0.6 L 2.2 7.4"},
    {'8', "A 3 2.3 2.0 1.7 0 360 A 3 5.7 2.4 1.7 0 360"},
    {'9', "A 3 2.7 2.4 2.1 0 360 M 5.4 2.7 L 5.1 5.0 A 2.5 5.0 2.6 2.4 0 110"},
    {'.', "D 3 7.0"},
    {',', "M 3.3 6.6 L 2.5 8.0"},
    {':', "D 3 2.8 D 3 7.0"},
    {';', "D 3 2.8 M 3.3 6.6 L 2.5 8.0"},
    {'!', "M 3 0.6 L 3 5.2 D 3 7.0"},
    {'?', "A 3 2.4 2.3 1.8 180 450 L 3 5.2 D 3 7.0"},
    {'\'', "M 3 0.6 L 3 2.4"},
    {'"', "M 2 0.6 L 2 2.4 M 4 0.6 L 4 2.4"},
    {'-', "M 1.2 4.2 L 4.8 4.2"},
    {'+', "M 1.0 4.2 L 5.0 4.2 M 3 2.2 L 3 6.2"},
    {'=', "M 1.0 3.2 L 5.0 3.2 M 1.0 5.2 L 5.0 5.2"},
    {'*', "M 3 1.6 L 3 6.0 M 1.2 2.6 L 4.8 5.0 M 4.8 2.6 L 1.2 5.0"},
    {'/', "M 5.2 0.6 L 0.8 7.4"},
    {'\\', "M 0.8 0.6 L 5.2 7.4"},
    {'%', "M 5.2 0.6 L 0.8 7.4 A 1.6 1.9 1.0 1.3 0 360 A 4.4 6.1 1.0 1.3 0 360"},
    {'#', "M 2.2 0.8 L 1.6 7.2 M 4.4 0.8 L 3.8 7.2 M 0.6 2.9 L 5.4 2.9 M 0.6 5.1 L 5.4 5.1"},
    {'(', "A 4.8 4 2.8 3.8 115 245"},
    {')', "A 1.2 4 2.8 3.8 65 -65"},
    {'[', "M 4.2 0.4 L 1.8 0.4 L 1.8 7.6 L 4.2 7.6"},
    {']', "M 1.8 0.4 L 4.2 0.4 L 4.2 7.6 L 1.8 7.6"},
    {'<', "M 4.8 1.4 L 1.2 4 L 4.8 6.6"},
    {'>', "M 1.2 1.4 L 4.8 4 L 1.2 6.6"},
    {'_', "M 0.2 7.8 L 5.8 7.8"},
    {'|', "M 3 0.2 L 3 7.8"},
    {'&', "A 2.6 2.2 1.5 1.6 0 330 L 5.4 7.4 M 3.4 3.8 A 2.6 5.6 2.0 1.8 -60 250 L 5.4 4.8"},
    {'$', "A 3 2.6 2.2 1.5 -25 -270 A 3 5.4 2.3 1.5 -90 155 M 3 0.0 L 3 8.0"},
    {'@', "A 3 4 2.6 3.4 20 340 A 3.0 4.2 1.0 1.4 0 360 M 4.0 4.2 L 4.0 5.6 L 5.4 5.4"},
};

struct Segment {
    float x0;
    float y0;
    float x1;
    float y1;
    float halfWidth;
};

float StrokeHalfWidth(float dx, float dy)
{
    float length = sqrtf(dx * dx + dy * dy);
    if (length < 1e-5f)
        return DOT * 0.5f;
    float upright = fabsf(dy) / length;
    return (THIN + (THICK - THIN) * upright * upright) * 0.5f;
}

void AddLine(std::vector<Segment>& out, float x0, float y0, float x1, float y1)
{
    out.push_back({x0, y0, x1, y1, StrokeHalfWidth(x1 - x0, y1 - y0)});
}

// Reads the next number of a path and moves past it.
float Number(const char*& p)
{
    char* end = nullptr;
    float value = strtof(p, &end);
    p = end;
    return value;
}

std::vector<Segment> ParsePath(const char* path)
{
    std::vector<Segment> segments;
    float penX = 0.0f;
    float penY = 0.0f;
    for (const char* p = path; *p != '\0';) {
        char command = *p++;
        if (command == 'M') {
            penX = Number(p);
            penY = Number(p);
        } else if (command == 'L') {
            float x = Number(p);
            float y = Number(p);
            AddLine(segments, penX, penY, x, y);
            penX = x;
            penY = y;
        } else if (command == 'D') {
            float x = Number(p);
            float y = Number(p);
            segments.push_back({x, y, x, y, DOT * 0.5f});
        } else if (command == 'A') {
            float cx = Number(p);
            float cy = Number(p);
            float rx = Number(p);
            float ry = Number(p);
            float from = Number(p) * 3.14159265f / 180.0f;
            float to = Number(p) * 3.14159265f / 180.0f;
            int pieces = std::max(4, static_cast<int>(fabsf(to - from) / (2.0f * 3.14159265f) * ARC_PIECES));
            float x = cx + rx * cosf(from);
            float y = cy + ry * sinf(from);
            for (int i = 1; i <= pieces; i++) {
                float a = from + (to - from) * i / pieces;
                float nx = cx + rx * cosf(a);
                float ny = cy + ry * sinf(a);
                AddLine(segments, x, y, nx, ny);
                x = nx;
                y = ny;
            }
            penX = x;
            penY = y;
        }
    }
    return segments;
}

// Distance from a point to a segment.
float Distance(const Segment& s, float x, float y)
{
    float dx = s.x1 - s.x0;
    float dy = s.y1 - s.y0;
    float lengthSq = dx * dx + dy * dy;
    float t = lengthSq > 0.0f ? ((x - s.x0) * dx + (y - s.y0) * dy) / lengthSq : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    float px = s.x0 + dx * t - x;
    float py = s.y0 + dy * t - y;
    return sqrtf(px * px + py * py);
}

// Marks the subsamples each stroke covers (visiting only the stroke's bounding box), then averages them per pixel.
void DrawGlyph(ImageData& image, int code, const std::vector<Segment>& segments)
{
    constexpr int SUBSAMPLES = 2;
    constexpr int SIDE = FONT_CELL_PIXELS * SUBSAMPLES;
    constexpr float UNITS_PER_SAMPLE = 1.0f / (FONT_UNIT_PIXELS * SUBSAMPLES);
    std::vector<uint8_t> covered(SIDE * SIDE, 0);
    for (const Segment& s : segments) {
        float reach = s.halfWidth + UNITS_PER_SAMPLE;
        auto toSample = [](float unit) {
            return static_cast<int>((unit + FONT_MARGIN) * FONT_UNIT_PIXELS * SUBSAMPLES);
        };
        int x0 = std::max(toSample(std::min(s.x0, s.x1) - reach), 0);
        int x1 = std::min(toSample(std::max(s.x0, s.x1) + reach) + 1, SIDE - 1);
        int y0 = std::max(toSample(std::min(s.y0, s.y1) - reach), 0);
        int y1 = std::min(toSample(std::max(s.y0, s.y1) + reach) + 1, SIDE - 1);
        for (int y = y0; y <= y1; y++) {
            for (int x = x0; x <= x1; x++) {
                float ux = (x + 0.5f) * UNITS_PER_SAMPLE - FONT_MARGIN;
                float uy = (y + 0.5f) * UNITS_PER_SAMPLE - FONT_MARGIN;
                if (Distance(s, ux, uy) <= s.halfWidth)
                    covered[y * SIDE + x] = 1;
            }
        }
    }
    int cellX = (code % FONT_COLUMNS) * FONT_CELL_PIXELS;
    int cellY = (code / FONT_COLUMNS) * FONT_CELL_PIXELS;
    for (int y = 0; y < FONT_CELL_PIXELS; y++) {
        for (int x = 0; x < FONT_CELL_PIXELS; x++) {
            int count = 0;
            for (int sy = 0; sy < SUBSAMPLES; sy++) {
                for (int sx = 0; sx < SUBSAMPLES; sx++)
                    count += covered[(y * SUBSAMPLES + sy) * SIDE + x * SUBSAMPLES + sx];
            }
            uint32_t alpha = static_cast<uint32_t>(count * 255 / (SUBSAMPLES * SUBSAMPLES));
            image.pixels[(cellY + y) * FONT_TEXTURE_WIDTH + cellX + x] = (alpha << 24) | 0x00FFFFFFu;
        }
    }
}

} // namespace

ImageData BuildDecoFont()
{
    ImageData image;
    image.width = FONT_TEXTURE_WIDTH;
    image.height = FONT_TEXTURE_HEIGHT;
    image.pixels.assign(FONT_TEXTURE_WIDTH * FONT_TEXTURE_HEIGHT, 0x00FFFFFFu);
    for (const GlyphPath& glyph : GLYPHS)
        DrawGlyph(image, static_cast<unsigned char>(glyph.code), ParsePath(glyph.path));
    int solidX = (FONT_SOLID_CELL % FONT_COLUMNS) * FONT_CELL_PIXELS;
    int solidY = (FONT_SOLID_CELL / FONT_COLUMNS) * FONT_CELL_PIXELS;
    for (int y = 0; y < FONT_CELL_PIXELS; y++) {
        for (int x = 0; x < FONT_CELL_PIXELS; x++)
            image.pixels[(solidY + y) * FONT_TEXTURE_WIDTH + solidX + x] = 0xFFFFFFFFu;
    }
    return image;
}

} // namespace render
