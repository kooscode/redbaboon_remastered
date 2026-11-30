// The loading screen: a 1930s adventure serial's opening reel while the loading thread builds the world. A film
// leader counts down on black, then the title card comes up on aged paper: RED BABOON in deco capitals, the chapter
// card "Chapter One: Raid on Isla Platano", and a survey map of the island drawn from the real terrain (contours,
// hill shading, the canyon, the harbour, the pirates' roost) on which the Captain's crimson fighter flies a dotted
// route from the harbour to the pirates' roost as the loading advances. Film grain, gate weave, flicker, scratches
// and a vignette over it all, and the Captain's portrait bleeding faintly through like a television on the fritz
// (intro_screen.cpp); when the world is ready the reel dissolves into the island in colour (main.cpp draws
// the title scene under it). Everything here is made by code: the paper, the grain, the map, the silhouette.
#include "game/world.h"

#include <stdio.h>
#include <string.h>

#include <algorithm>
#include <vector>

namespace game {

namespace {

// Textures of the screen and their sizes.
constexpr int PAPER_SIZE = 256;
constexpr int GRAIN_SIZE = 128;
constexpr int VIGNETTE_SIZE = 128;
constexpr int SILHOUETTE_SIZE = 128;
constexpr int MAP_SIZE = 512;

// Ink colours (0xAARRGGBB): dark brown ink, a lighter ink, oxblood, a bruised red for the route.
constexpr uint32_t INK = 0xFF24180F;
constexpr uint32_t INK_SOFT = 0xFF4A3424;
constexpr uint32_t OXBLOOD = 0xFF6A1410;
constexpr uint32_t ROUTE = 0xFF7E1C14;
// The status band's colours: bone text on a dark backing strip, a lit oxblood for the cursor, brass for the bar's
// frame and hairlines, and the bar's oxblood fill with its highlight on a near-black track.
constexpr uint32_t BONE = 0xFFE6DAC0;
constexpr uint32_t OXBLOOD_LIT = 0xFFC0402E;
constexpr uint32_t BRASS = 0xFFB08A4A;
constexpr uint32_t STRIP = 0xFF1A120C;
constexpr uint32_t TRACK = 0xFF120B08;
constexpr uint32_t FILL = 0xFF8E1E15;
constexpr uint32_t FILL_LIGHT = 0xFFB8442E;

// The timeline (seconds from the start): the leader's countdown, then the title card fades in.
constexpr float LEADER_TIME = 1.9f;
constexpr float CARD_FADE = 0.8f;
constexpr float MAP_REVEAL = 1.2f;   // the map's fade after the card's
constexpr float CHAPTER_DELAY = 1.6f;

// The font's metrics in its units (render.h): a glyph is 6 wide and the pen advances 7.
constexpr float GLYPH_WIDTH_UNITS = 6.0f;
constexpr float GLYPH_ADVANCE_UNITS = 7.0f;

// The status band near the bottom: its share of the screen's width, the margin under it (a share of the height, the
// TV's safe area), the text's scale, the bar's height and the backing strip's height and opacity.
constexpr float STATUS_WIDTH = 0.84f;
constexpr float STATUS_SAFE_MARGIN = 0.075f;
constexpr float STATUS_SCALE = 2.0f;
constexpr float BAR_HEIGHT = 12.0f;
constexpr float STRIP_HEIGHT = 56.0f;
constexpr float STRIP_ALPHA = 0.66f;
// The map's top margin, and the share of its side the status band may cover at its foot.
constexpr float MAP_TOP = 22.0f;
constexpr float MAP_UNDER_BAND = 0.1f;

// Map contour interval (metres) and the land's height for the hill shading's full darkness.
constexpr float CONTOUR_STEP = 100.0f;

struct Screen {
    render::TextureId paper = render::NO_TEXTURE;
    render::TextureId grain = render::NO_TEXTURE;
    render::TextureId vignette = render::NO_TEXTURE;
    render::TextureId silhouette = render::NO_TEXTURE;
    render::TextureId map = render::NO_TEXTURE;  // made by the loading thread
    float mapSize = 8000.0f;                     // metres the map spans
    Vec2 route[16];                              // the flight route in map coordinates (0..1)
    int routePoints = 0;
    Vec2 labels[4];                              // harbour, canyon, volcano, roost
    float shownMap = 0.0f;                       // the time the map became ready to show
};

Screen screen;

// --- Small helpers

uint32_t Hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

float HashUnit(int x, int y, uint32_t seed)
{
    return static_cast<float>(Hash(static_cast<uint32_t>(x) * 73856093u ^ static_cast<uint32_t>(y) * 19349663u ^
                                   seed) & 0xFFFF) / 65535.0f;
}

// Smooth value noise in 0..1 with wrap-around at `period` cells.
float ValueNoise(float x, float y, int period, uint32_t seed)
{
    int x0 = static_cast<int>(floorf(x));
    int y0 = static_cast<int>(floorf(y));
    float fx = x - x0;
    float fy = y - y0;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    auto at = [&](int cx, int cy) {
        return HashUnit(((cx % period) + period) % period, ((cy % period) + period) % period, seed);
    };
    float top = Lerp(at(x0, y0), at(x0 + 1, y0), fx);
    float bottom = Lerp(at(x0, y0 + 1), at(x0 + 1, y0 + 1), fx);
    return Lerp(top, bottom, fy);
}

// Fractal noise in 0..1, tiling every `period` cells of the first octave.
float Fractal(float x, float y, int period, uint32_t seed, int octaves)
{
    float sum = 0.0f;
    float weight = 0.5f;
    float total = 0.0f;
    for (int i = 0; i < octaves; i++) {
        sum += ValueNoise(x, y, period, seed + i * 977u) * weight;
        total += weight;
        x *= 2.0f;
        y *= 2.0f;
        period *= 2;
        weight *= 0.5f;
    }
    return sum / total;
}

uint32_t WithAlpha(uint32_t color, float alpha)
{
    uint32_t a = static_cast<uint32_t>(Clamp(alpha, 0.0f, 1.0f) * ((color >> 24) & 0xFF));
    return (color & 0x00FFFFFFu) | (a << 24);
}

// --- Textures

// Aged paper: a warm, uneven tone with water stains, fibres and foxing spots; tiles.
ImageData MakePaper()
{
    ImageData image;
    image.width = PAPER_SIZE;
    image.height = PAPER_SIZE;
    image.pixels.resize(PAPER_SIZE * PAPER_SIZE);
    for (int y = 0; y < PAPER_SIZE; y++) {
        for (int x = 0; x < PAPER_SIZE; x++) {
            float u = x / 32.0f;
            float v = y / 32.0f;
            float tone = Fractal(u, v, 8, 11u, 5);
            float stain = Fractal(u * 0.5f, v * 0.5f, 4, 23u, 3);
            stain = Clamp((stain - 0.58f) * 6.0f, 0.0f, 1.0f);
            float fibre = HashUnit(x, y / 3, 5u) * 0.06f + HashUnit(x / 5, y, 7u) * 0.04f;
            float fox = HashUnit(x / 2, y / 2, 13u) > 0.9975f ? 0.35f : 0.0f;
            float light = 0.84f + 0.16f * tone - 0.12f * stain - fibre - fox;
            Vec3 base(0.80f, 0.70f, 0.52f);
            Vec3 color = base * light + Vec3(-0.03f, -0.04f, -0.06f) * stain;
            image.pixels[y * PAPER_SIZE + x] = PackARGB(color.x, color.y, color.z, 1.0f);
        }
    }
    return image;
}

// Film grain: grey noise around mid grey with an alpha of its strength; drawn tiled at random offsets each frame.
ImageData MakeGrain()
{
    ImageData image;
    image.width = GRAIN_SIZE;
    image.height = GRAIN_SIZE;
    image.pixels.resize(GRAIN_SIZE * GRAIN_SIZE);
    for (int y = 0; y < GRAIN_SIZE; y++) {
        for (int x = 0; x < GRAIN_SIZE; x++) {
            float n = (HashUnit(x, y, 31u) + HashUnit(x, y, 37u) + HashUnit(x, y, 41u)) / 3.0f;
            float level = n > 0.5f ? 1.0f : 0.0f;
            float strength = fabsf(n - 0.5f) * 2.0f;
            image.pixels[y * GRAIN_SIZE + x] = PackARGB(level, level, level, strength);
        }
    }
    return image;
}

// Vignette: transparent in the middle, dark brown toward the corners.
ImageData MakeVignette()
{
    ImageData image;
    image.width = VIGNETTE_SIZE;
    image.height = VIGNETTE_SIZE;
    image.pixels.resize(VIGNETTE_SIZE * VIGNETTE_SIZE);
    for (int y = 0; y < VIGNETTE_SIZE; y++) {
        for (int x = 0; x < VIGNETTE_SIZE; x++) {
            float dx = (x + 0.5f) / VIGNETTE_SIZE * 2.0f - 1.0f;
            float dy = (y + 0.5f) / VIGNETTE_SIZE * 2.0f - 1.0f;
            float r = sqrtf(dx * dx * 0.8f + dy * dy);
            float a = Clamp((r - 0.55f) / 0.75f, 0.0f, 1.0f);
            a = a * a * (3.0f - 2.0f * a) * 0.92f;
            float dither = (HashUnit(x, y, 3u) - 0.5f) * 0.03f;
            image.pixels[y * VIGNETTE_SIZE + x] = PackARGB(0.06f, 0.035f, 0.02f, Clamp(a + dither, 0.0f, 1.0f));
        }
    }
    return image;
}

// The Captain's heavy radial-engine fighter from above, nose up: a white mask (tinted when drawn) with a darker
// line along the panel seams, the engine's cowl ring at the front and the tail plane.
ImageData MakeSilhouette()
{
    ImageData image;
    image.width = SILHOUETTE_SIZE;
    image.height = SILHOUETTE_SIZE;
    image.pixels.assign(SILHOUETTE_SIZE * SILHOUETTE_SIZE, 0);
    constexpr int SAMPLES = 3;
    for (int y = 0; y < SILHOUETTE_SIZE; y++) {
        for (int x = 0; x < SILHOUETTE_SIZE; x++) {
            float cover = 0.0f;
            float shade = 0.0f;
            for (int s = 0; s < SAMPLES * SAMPLES; s++) {
                float u = (x + (s % SAMPLES + 0.5f) / SAMPLES) / SILHOUETTE_SIZE * 2.0f - 1.0f;
                float v = (y + (s / SAMPLES + 0.5f) / SAMPLES) / SILHOUETTE_SIZE * 2.0f - 1.0f;
                // Fuselage: a long teardrop from the cowl (v = -0.82) to the tail (v = 0.9).
                float along = (v + 0.82f) / 1.72f;
                float half = 0.11f * sinf(Clamp(along, 0.0f, 1.0f) * PI * 0.92f + 0.25f);
                bool body = along >= 0.0f && along <= 1.0f && fabsf(u) < half;
                // Wings: straight leading edge, tapered trailing edge, rounded tips.
                float span = fabsf(u);
                float lead = -0.22f + span * 0.05f;
                float trail = 0.06f - span * 0.10f;
                bool wing = span < 0.94f && v > lead && v < trail && (span < 0.86f || v < lead + 0.12f);
                // Tail plane.
                bool tail = span < 0.34f && v > 0.66f && v < 0.82f - span * 0.2f;
                bool cowl = along >= 0.0f && along < 0.08f && fabsf(u) < 0.125f;
                if (body || wing || tail || cowl) {
                    cover += 1.0f;
                    bool seam = (wing && fabsf(span - 0.3f) < 0.012f) || (body && fabsf(u) < 0.008f) || cowl;
                    shade += seam ? 0.55f : 1.0f;
                }
            }
            if (cover > 0.0f) {
                float light = shade / cover;
                image.pixels[y * SILHOUETTE_SIZE + x] = PackARGB(light, light, light, cover / (SAMPLES * SAMPLES));
            }
        }
    }
    return image;
}

// Map coordinates (0..1, north up) of a world point.
Vec2 MapPoint(const Vec3& world)
{
    return Vec2{world.x / screen.mapSize + 0.5f, world.z / screen.mapSize + 0.5f};
}

// The survey map: sea washed in a faded slate tone with hatching along the coast, land in sepia with hill shading
// from the north-west, ink contours every CONTOUR_STEP metres and a heavier coastline, a grid every kilometre. The
// alpha lets the paper show through.
ImageData MakeMap(const content::Terrain& terrain)
{
    ImageData image;
    image.width = MAP_SIZE;
    image.height = MAP_SIZE;
    image.pixels.resize(MAP_SIZE * MAP_SIZE);
    float size = screen.mapSize;
    float cell = size / MAP_SIZE;
    std::vector<float> height(MAP_SIZE * MAP_SIZE);
    for (int y = 0; y < MAP_SIZE; y++) {
        for (int x = 0; x < MAP_SIZE; x++)
            height[y * MAP_SIZE + x] = terrain.HeightAt((x + 0.5f) * cell - size * 0.5f, (y + 0.5f) * cell - size * 0.5f);
    }
    auto at = [&](int x, int y) {
        return height[std::clamp(y, 0, MAP_SIZE - 1) * MAP_SIZE + std::clamp(x, 0, MAP_SIZE - 1)];
    };
    for (int y = 0; y < MAP_SIZE; y++) {
        for (int x = 0; x < MAP_SIZE; x++) {
            float h = at(x, y);
            Vec3 ink(0.16f, 0.10f, 0.06f);
            Vec3 color;
            float alpha;
            if (h <= 0.0f) {
                // Sea: deeper further out; wave hatching near the shore.
                float shore = 1.0f;
                for (int r = 2; r <= 10; r += 4) {
                    if (at(x + r, y) > 0.0f || at(x - r, y) > 0.0f || at(x, y + r) > 0.0f || at(x, y - r) > 0.0f)
                        shore = std::min(shore, r / 12.0f);
                }
                bool hatch = shore < 1.0f && (y % 5 == 0) && HashUnit(x / 6, y, 3u) > 0.35f;
                color = Lerp(Vec3(0.40f, 0.42f, 0.38f), Vec3(0.30f, 0.33f, 0.32f), Clamp(-h / 60.0f, 0.0f, 1.0f));
                alpha = 0.32f + (hatch ? 0.35f : 0.0f);
                if (hatch)
                    color = ink;
            } else {
                float dx = at(x + 1, y) - at(x - 1, y);
                float dy = at(x, y + 1) - at(x, y - 1);
                float shading = Clamp(0.5f + (-dx - dy) / (cell * 4.0f), 0.0f, 1.0f);
                Vec3 low(0.62f, 0.50f, 0.32f);
                Vec3 high(0.42f, 0.30f, 0.20f);
                color = Lerp(low, high, Clamp(h / 600.0f, 0.0f, 1.0f)) * (0.72f + 0.45f * shading);
                alpha = 0.55f;
                // Jungle stipple on the gentle green slopes.
                float slope = sqrtf(dx * dx + dy * dy) / (2.0f * cell);
                if (h > 12.0f && h < 380.0f && slope < 0.55f && HashUnit(x, y, 17u) > 0.82f) {
                    color = ink;
                    alpha = 0.5f;
                }
            }
            // Contours and the coastline.
            int band = static_cast<int>(floorf(h / CONTOUR_STEP));
            int bandRight = static_cast<int>(floorf(at(x + 1, y) / CONTOUR_STEP));
            int bandDown = static_cast<int>(floorf(at(x, y + 1) / CONTOUR_STEP));
            bool coast = (h > 0.0f) != (at(x + 1, y) > 0.0f) || (h > 0.0f) != (at(x, y + 1) > 0.0f);
            if (coast) {
                color = ink;
                alpha = 0.95f;
            } else if (h > 0.0f && (band != bandRight || band != bandDown)) {
                color = ink;
                alpha = 0.6f;
            }
            // The kilometre grid.
            float worldX = (x + 0.5f) * cell - size * 0.5f;
            float worldZ = (y + 0.5f) * cell - size * 0.5f;
            if (fabsf(fmodf(worldX + 100000.0f, 1000.0f)) < cell * 0.6f ||
                fabsf(fmodf(worldZ + 100000.0f, 1000.0f)) < cell * 0.6f) {
                color = Lerp(color, ink, 0.5f);
                alpha = std::max(alpha, 0.35f);
            }
            // Ragged, faded edges.
            float edge = std::min(std::min(x, MAP_SIZE - 1 - x), std::min(y, MAP_SIZE - 1 - y)) / 24.0f;
            alpha *= Clamp(edge + (HashUnit(x / 4, y / 4, 9u) - 0.5f) * 0.4f, 0.0f, 1.0f);
            image.pixels[y * MAP_SIZE + x] = PackARGB(color.x, color.y, color.z, alpha);
        }
    }
    return image;
}

// --- Drawing

// The film leader: a sweep around a ring with the count in the middle, crosshairs, grain.
void DrawLeader(float time, float w, float h)
{
    render::DrawRect(0.0f, 0.0f, w, h, 0xFF0C0907);
    float cx = w * 0.5f;
    float cy = h * 0.5f;
    float radius = h * 0.3f;
    int count = 3 - static_cast<int>(time / (LEADER_TIME / 3.0f));
    float sweep = fmodf(time, LEADER_TIME / 3.0f) / (LEADER_TIME / 3.0f);
    // The sweep: thin spokes up to the current angle.
    int spokes = static_cast<int>(sweep * 90.0f);
    for (int i = 0; i < spokes; i++) {
        float a = -PI * 0.5f + i * (2.0f * PI / 90.0f);
        render::DrawImageRotated(render::NO_TEXTURE, cx + cosf(a) * radius * 0.5f, cy + sinf(a) * radius * 0.5f,
                                 radius, 3.0f, a, 0.0f, 0.0f, 1.0f, 1.0f, 0x30C8B89A, render::Blend::ALPHA);
    }
    // Two rings and the crosshairs.
    for (int i = 0; i < 120; i++) {
        float a = i * (2.0f * PI / 120.0f);
        float r = i % 2 == 0 ? radius : radius * 0.86f;
        render::DrawRect(cx + cosf(a) * r - 1.0f, cy + sinf(a) * r - 1.0f, 2.0f, 2.0f, 0xB0C8B89A);
    }
    render::DrawRect(cx - radius * 1.3f, cy - 0.5f, radius * 2.6f, 1.0f, 0x80C8B89A);
    render::DrawRect(cx - 0.5f, cy - radius * 1.3f, 1.0f, radius * 2.6f, 0x80C8B89A);
    if (count >= 1) {
        char text[4];
        snprintf(text, sizeof(text), "%d", count);
        float scale = 9.0f;
        render::DrawText(cx - render::TextWidth(scale, text) * 0.5f, cy - 4.0f * scale, scale, 0xFFD8C8A6, text);
    }
}

// Text centred on cx with a soft ink shadow.
void CenteredText(float cx, float y, float scale, uint32_t color, const char* text, float alpha)
{
    float x = cx - render::TextWidth(scale, text) * 0.5f;
    render::DrawText(x + scale * 0.35f, y + scale * 0.35f, scale, WithAlpha(0x60000000, alpha), text);
    render::DrawText(x, y, scale, WithAlpha(color, alpha), text);
}

// Text with extra space between the letters (deco titling), centred on cx.
void SpacedText(float cx, float y, float scale, float spacing, uint32_t color, const char* text, float alpha)
{
    int length = static_cast<int>(strlen(text));
    float advance = GLYPH_ADVANCE_UNITS * scale + spacing;
    float width = length * advance - spacing - (GLYPH_ADVANCE_UNITS - GLYPH_WIDTH_UNITS) * scale;
    float x = cx - width * 0.5f;
    char glyph[2] = {0, 0};
    for (int i = 0; i < length; i++) {
        glyph[0] = text[i];
        render::DrawText(x, y, scale, WithAlpha(color, alpha), glyph);
        x += advance;
    }
}

// A deco rule: a long hairline with a diamond in the middle.
void Rule(float cx, float y, float width, uint32_t color, float alpha)
{
    render::DrawRect(cx - width * 0.5f, y, width, 1.0f, WithAlpha(color, alpha));
    render::DrawRect(cx - width * 0.5f, y + 3.0f, width, 1.0f, WithAlpha(color, alpha * 0.6f));
    render::DrawImageRotated(render::NO_TEXTURE, cx, y + 2.0f, 7.0f, 7.0f, PI * 0.25f, 0.0f, 0.0f, 1.0f, 1.0f,
                             WithAlpha(color, alpha), render::Blend::ALPHA);
}

// The status line in the typewriter's words for each loading step.
const char* StatusLine(const char* step)
{
    struct Line {
        const char* step;
        const char* text;
    };
    static const Line LINES[] = {
        {"Starting", "THREADING THE REEL"},
        {"Island", "SURVEYING ISLA PLATANO"},
        {"Palms", "GROWING THE JUNGLE"},
        {"Sea", "CHARTING THE REEFS"},
        {"Planes", "FUELLING THE FIGHTERS"},
        {"Zeppelin", "RIGGING THE SILVERBACK"},
        {"Textures", "WEATHERING THE PAINT"},
        {"Ready", "ALL ENGINES TURNING"},
    };
    for (const Line& line : LINES) {
        if (strcmp(line.step, step) == 0)
            return line.text;
    }
    return "STAND BY";
}

// The dotted route up to `progress` (0..1 of its length), the rest pencilled faintly ahead, and the fighter at
// its head. Returns nothing; map is the screen rectangle of the map.
void DrawRoute(float mapX, float mapY, float mapSide, float progress, float alpha, float time)
{
    if (screen.routePoints < 2)
        return;
    float lengths[16];
    float total = 0.0f;
    for (int i = 0; i + 1 < screen.routePoints; i++) {
        Vec2 d = {screen.route[i + 1].x - screen.route[i].x, screen.route[i + 1].y - screen.route[i].y};
        lengths[i] = sqrtf(d.x * d.x + d.y * d.y);
        total += lengths[i];
    }
    float reached = total * Clamp(progress, 0.0f, 1.0f);
    float walked = 0.0f;
    Vec2 head = screen.route[0];
    float heading = 0.0f;
    constexpr float DOT_STEP = 0.012f;
    for (int i = 0; i + 1 < screen.routePoints; i++) {
        Vec2 a = screen.route[i];
        Vec2 b = screen.route[i + 1];
        for (float t = 0.0f; t < lengths[i]; t += DOT_STEP) {
            float along = walked + t;
            float f = t / lengths[i];
            Vec2 p = {a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f};
            bool done = along <= reached;
            float size = done ? 3.0f : 1.6f;
            uint32_t color = done ? WithAlpha(ROUTE, alpha) : WithAlpha(INK_SOFT, alpha * 0.45f);
            render::DrawRect(mapX + p.x * mapSide - size * 0.5f, mapY + p.y * mapSide - size * 0.5f, size, size,
                             color);
            if (done) {
                head = p;
                heading = atan2f(b.y - a.y, b.x - a.x);
            }
        }
        walked += lengths[i];
    }
    // The fighter, banking gently as it flies, with its shadow offset on the paper.
    float bob = sinf(time * 1.7f) * 0.06f;
    float x = mapX + head.x * mapSide;
    float y = mapY + head.y * mapSide;
    float size = mapSide * 0.15f;
    float angle = heading + PI * 0.5f + bob;
    render::DrawImageRotated(screen.silhouette, x + 6.0f, y + 8.0f, size, size, angle, 0.0f, 0.0f, 1.0f, 1.0f,
                             WithAlpha(0x50000000, alpha), render::Blend::ALPHA);
    render::DrawImageRotated(screen.silhouette, x, y, size, size, angle, 0.0f, 0.0f, 1.0f, 1.0f,
                             WithAlpha(0xFF6E1612, alpha), render::Blend::ALPHA);
}

// The map's place names, in small ink capitals, and the pirates' roost marked with a red cross.
void DrawLabels(float mapX, float mapY, float mapSide, float alpha)
{
    static const char* const NAMES[4] = {"HARBOUR", "THE CANYON", "THE VOLCANO", "PIRATE ROOST"};
    for (int i = 0; i < 4; i++) {
        float x = mapX + screen.labels[i].x * mapSide;
        float y = mapY + screen.labels[i].y * mapSide;
        float scale = 1.15f;
        render::DrawText(x - render::TextWidth(scale, NAMES[i]) * 0.5f, y + 8.0f, scale, WithAlpha(INK, alpha * 0.85f),
                         NAMES[i]);
    }
    float rx = mapX + screen.labels[3].x * mapSide;
    float ry = mapY + screen.labels[3].y * mapSide;
    render::DrawImageRotated(render::NO_TEXTURE, rx, ry, 16.0f, 2.5f, PI * 0.25f, 0.0f, 0.0f, 1.0f, 1.0f,
                             WithAlpha(OXBLOOD, alpha), render::Blend::ALPHA);
    render::DrawImageRotated(render::NO_TEXTURE, rx, ry, 16.0f, 2.5f, -PI * 0.25f, 0.0f, 0.0f, 1.0f, 1.0f,
                             WithAlpha(OXBLOOD, alpha), render::Blend::ALPHA);
}

// The top of the status band's backing strip.
float StatusStripTop(float h)
{
    return h * (1.0f - STATUS_SAFE_MARGIN) - STRIP_HEIGHT;
}

// The status band across the bottom of the screen: on a dark strip with soft ends and brass hairlines, the
// typewriter's status line in bone with a blinking oxblood cursor, the percentage in bone at the right end, and under
// them a thick progress bar: an oxblood fill on a dark track in a brass frame, ticked every tenth.
void DrawStatus(float time, float progress, const char* step, float w, float h, float weaveY, float alpha)
{
    float bandWidth = w * STATUS_WIDTH;
    float x = (w - bandWidth) * 0.5f;
    float top = StatusStripTop(h) + weaveY;
    // The strip, its ends fading out over 32 units.
    constexpr int FADE_STEPS = 4;
    constexpr float FADE_STEP = 8.0f;
    float inner = 14.0f;
    render::DrawRect(x - inner, top, bandWidth + inner * 2.0f, STRIP_HEIGHT, WithAlpha(STRIP, STRIP_ALPHA * alpha));
    for (int i = 0; i < FADE_STEPS; i++) {
        float fade = STRIP_ALPHA * alpha * (FADE_STEPS - i) / (FADE_STEPS + 1.0f);
        float offset = inner + FADE_STEP * i;
        render::DrawRect(x - offset - FADE_STEP, top + 2.0f, FADE_STEP, STRIP_HEIGHT - 4.0f, WithAlpha(STRIP, fade));
        render::DrawRect(x + bandWidth + offset, top + 2.0f, FADE_STEP, STRIP_HEIGHT - 4.0f, WithAlpha(STRIP, fade));
    }
    render::DrawRect(x, top + 3.0f, bandWidth, 1.0f, WithAlpha(BRASS, alpha * 0.55f));
    render::DrawRect(x, top + STRIP_HEIGHT - 4.0f, bandWidth, 1.0f, WithAlpha(BRASS, alpha * 0.55f));

    // The status line, typed out, and the percentage.
    float fraction = Clamp(progress, 0.0f, 1.0f);
    const char* status = StatusLine(step);
    int typed = std::min(static_cast<int>(strlen(status)), static_cast<int>((time - LEADER_TIME) * 30.0f));
    char line[48];
    snprintf(line, sizeof(line), "%.*s", std::max(typed, 0), status);
    float textY = top + 10.0f;
    render::DrawTextShadow(x, textY, STATUS_SCALE, WithAlpha(BONE, alpha), line);
    if (fmodf(time, 0.8f) < 0.45f) {
        float cursorX = x + render::TextWidth(STATUS_SCALE, line) + STATUS_SCALE * 1.5f;
        render::DrawTextShadow(cursorX, textY, STATUS_SCALE, WithAlpha(OXBLOOD_LIT, alpha), "_");
    }
    char percent[8];
    snprintf(percent, sizeof(percent), "%d%%", static_cast<int>(fraction * 100.0f));
    float percentX = x + bandWidth - render::TextWidth(STATUS_SCALE, percent);
    render::DrawTextShadow(percentX, textY, STATUS_SCALE, WithAlpha(BONE, alpha), percent);

    // The bar: brass frame, dark track, the fill with a lighter top edge, the tenths, a bright head.
    float barY = top + STRIP_HEIGHT - 4.0f - 7.0f - BAR_HEIGHT;
    render::DrawRect(x - 2.0f, barY - 2.0f, bandWidth + 4.0f, BAR_HEIGHT + 4.0f, WithAlpha(BRASS, alpha * 0.9f));
    render::DrawRect(x - 1.0f, barY - 1.0f, bandWidth + 2.0f, BAR_HEIGHT + 2.0f, WithAlpha(TRACK, alpha));
    float filled = bandWidth * fraction;
    render::DrawRect(x, barY, filled, BAR_HEIGHT, WithAlpha(FILL, alpha));
    render::DrawRect(x, barY, filled, 3.0f, WithAlpha(FILL_LIGHT, alpha * 0.8f));
    for (int i = 1; i < 10; i++) {
        float tickX = x + bandWidth * i / 10.0f;
        float tickAlpha = tickX < x + filled ? 0.35f : 0.25f;
        render::DrawRect(tickX - 0.5f, barY, 1.0f, BAR_HEIGHT, WithAlpha(BRASS, alpha * tickAlpha));
    }
    if (fraction > 0.0f && fraction < 1.0f)
        render::DrawRect(x + filled - 2.0f, barY, 2.0f, BAR_HEIGHT, WithAlpha(BONE, alpha * 0.75f));
}

// Grain, flicker, dust, scratches and the vignette over the whole frame; strength 0..1.
void DrawFilm(float time, float w, float h, float strength)
{
    int frame = static_cast<int>(time * 24.0f);
    float u = HashUnit(frame, 1, 51u);
    float v = HashUnit(frame, 2, 51u);
    float tiles = h / 96.0f;
    render::DrawImage(screen.grain, 0.0f, 0.0f, w, h, u, v, u + tiles * w / h, v + tiles,
                      WithAlpha(0xFFFFFFFF, 0.16f * strength), render::Blend::ALPHA);
    float flicker = 0.03f + 0.06f * HashUnit(frame, 3, 51u);
    render::DrawRect(0.0f, 0.0f, w, h, WithAlpha(0xFF000000, flicker * strength));
    // Dust: a few dark specks for a frame or two.
    for (int i = 0; i < 6; i++) {
        if (HashUnit(frame, 10 + i, 53u) > 0.45f)
            continue;
        float x = HashUnit(frame, 20 + i, 53u) * w;
        float y = HashUnit(frame, 30 + i, 53u) * h;
        float size = 1.0f + 2.5f * HashUnit(frame, 40 + i, 53u);
        render::DrawRect(x, y, size, size * (0.6f + HashUnit(frame, 50 + i, 53u)), WithAlpha(0xC0100C08, strength));
    }
    // A scratch down the film that lives for a few frames.
    int scratch = frame / 7;
    if (HashUnit(scratch, 4, 57u) < 0.5f) {
        float x = HashUnit(scratch, 5, 57u) * w + sinf(time * 13.0f) * 2.0f;
        render::DrawRect(x, 0.0f, 1.0f, h, WithAlpha(0x60F0E6D0, strength));
    }
    render::DrawImage(screen.vignette, 0.0f, 0.0f, w, h, 0.0f, 0.0f, 1.0f, 1.0f, WithAlpha(0xFFFFFFFF, strength),
                      render::Blend::ALPHA);
}

} // namespace

// --- Interface

void PrepareLoadingScreen()
{
    screen.paper = render::CreateTexture(MakePaper(), true, true);
    screen.grain = render::CreateTexture(MakeGrain(), false, true);
    screen.vignette = render::CreateTexture(MakeVignette(), false, false);
    screen.silhouette = render::CreateTexture(MakeSilhouette(), true, false);
    CreateIntroArt();
}

void MakeLoadingMap(const content::Terrain& terrain)
{
    // The map spans the landmarks with a margin (not the whole sea around the island).
    const Vec3 marks[] = {content::HarbourPosition(), content::VolcanoCraterPosition(), content::PirateBasePosition(),
                          content::RingPosition(0), content::RingPosition(content::RingCount() - 1)};
    float reach = 0.0f;
    for (const Vec3& mark : marks)
        reach = std::max(reach, std::max(fabsf(mark.x), fabsf(mark.z)));
    screen.mapSize = std::min(terrain.size, (reach + 900.0f) * 2.0f);
    // The route: out of the harbour, east along the canyon's rings, over the volcano, to the pirates' roost.
    int points = 0;
    screen.route[points++] = MapPoint(content::HarbourPosition());
    int rings = content::RingCount();
    for (int i = 0; i < rings && points < 12; i += 2)
        screen.route[points++] = MapPoint(content::RingPosition(i));
    screen.route[points++] = MapPoint(content::VolcanoCraterPosition());
    screen.route[points++] = MapPoint(content::PirateBasePosition());
    screen.routePoints = points;
    screen.labels[0] = MapPoint(content::HarbourPosition());
    screen.labels[1] = MapPoint(content::RingPosition(rings / 2));
    screen.labels[2] = MapPoint(content::VolcanoCraterPosition());
    screen.labels[3] = MapPoint(content::PirateBasePosition());
    screen.map = render::CreateTexture(MakeMap(terrain), true, false, true);
}

void BeginLoadingFrame()
{
    render::Camera camera;
    render::BeginFrame(camera, WorldEnvironment());
}

void DrawLoadingScreen(float time, float progress, const char* step, float opacity)
{
    float w = static_cast<float>(render::ScreenWidth());
    float h = static_cast<float>(render::ScreenHeight());
    if (time < LEADER_TIME) {
        DrawLeader(time, w, h);
        DrawFilm(time, w, h, 1.0f);
        return;
    }
    float card = Clamp((time - LEADER_TIME) / CARD_FADE, 0.0f, 1.0f) * opacity;
    // Gate weave: the whole picture wanders by a fraction of a unit.
    int frame = static_cast<int>(time * 24.0f);
    float weaveX = (HashUnit(frame, 7, 61u) - 0.5f) * 1.2f;
    float weaveY = (HashUnit(frame, 8, 61u) - 0.5f) * 0.9f;
    render::DrawRect(0.0f, 0.0f, w, h, WithAlpha(0xFF0C0907, opacity));
    render::DrawImage(screen.paper, weaveX - 4.0f, weaveY - 4.0f, w + 8.0f, h + 8.0f, 0.0f, 0.0f, w / 256.0f * 1.2f,
                      h / 256.0f * 1.2f, WithAlpha(0xFFFFFFFF, card), render::Blend::ALPHA);

    // The map on the left, the title column on the right. The status band covers the map's foot (open sea and its
    // ragged edge) by at most MAP_UNDER_BAND of its side.
    float bandTop = StatusStripTop(h);
    float mapSide = std::min(std::min(h - 60.0f, w * 0.52f), (bandTop - MAP_TOP) / (1.0f - MAP_UNDER_BAND));
    float mapX = w * 0.04f + weaveX;
    float mapY = std::max(MAP_TOP, (bandTop - mapSide) * 0.5f) + weaveY;
    bool mapReady = screen.map != render::NO_TEXTURE;
    if (mapReady && screen.shownMap == 0.0f)
        screen.shownMap = std::max(time, LEADER_TIME + CARD_FADE * 0.5f);
    float mapAlpha = mapReady ? Clamp((time - screen.shownMap) / MAP_REVEAL, 0.0f, 1.0f) * opacity : 0.0f;
    if (mapAlpha > 0.0f) {
        render::DrawImage(screen.map, mapX, mapY, mapSide, mapSide, 0.0f, 0.0f, 1.0f, 1.0f,
                          WithAlpha(0xFFFFFFFF, mapAlpha), render::Blend::ALPHA);
        DrawLabels(mapX, mapY, mapSide, mapAlpha);
        DrawRoute(mapX, mapY, mapSide, progress, mapAlpha, time);
        // A compass mark in the map's corner.
        float cx = mapX + mapSide * 0.9f;
        float cy = mapY + mapSide * 0.1f;
        render::DrawImageRotated(render::NO_TEXTURE, cx, cy, 2.0f, 34.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                 WithAlpha(INK, mapAlpha), render::Blend::ALPHA);
        render::DrawImageRotated(render::NO_TEXTURE, cx, cy, 34.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                 WithAlpha(INK, mapAlpha), render::Blend::ALPHA);
        render::DrawText(cx - 3.0f, cy - 31.0f, 1.0f, WithAlpha(INK, mapAlpha), "N");
    }

    // The Captain on a broken television, bleeding faintly through the whole reel under its text.
    DrawIntroPortrait(time - LEADER_TIME, card);

    float column = mapX + mapSide + (w - mapX - mapSide) * 0.5f;
    float top = h * 0.12f + weaveY;
    SpacedText(column, top, 1.2f, 3.0f, INK_SOFT, "A SERIAL OF THE SKIES", card);
    Rule(column, top + 16.0f, 230.0f, INK, card);
    CenteredText(column, top + 30.0f, 4.6f, OXBLOOD, "RED", card);
    CenteredText(column, top + 76.0f, 4.6f, OXBLOOD, "BABOON", card);
    SpacedText(column, top + 124.0f, 1.6f, 5.0f, INK, "REMASTERED", card);
    Rule(column, top + 144.0f, 230.0f, INK, card);

    // The chapter card: a double-ruled box.
    float chapter = Clamp((time - LEADER_TIME - CHAPTER_DELAY) / CARD_FADE, 0.0f, 1.0f) * opacity;
    if (chapter > 0.0f) {
        // At 4:3 the column is narrower: the box and its title shrink to stay on the screen and off the map.
        float boxW = std::min(300.0f, (w - column) * 2.0f - 12.0f);
        float boxH = 74.0f;
        float bx = column - boxW * 0.5f;
        float by = top + 172.0f;
        render::DrawRect(bx, by, boxW, boxH, WithAlpha(0x40200F08, chapter));
        render::DrawRect(bx, by, boxW, 1.5f, WithAlpha(INK, chapter));
        render::DrawRect(bx, by + boxH - 1.5f, boxW, 1.5f, WithAlpha(INK, chapter));
        render::DrawRect(bx + 4.0f, by + 4.0f, boxW - 8.0f, 1.0f, WithAlpha(INK, chapter * 0.6f));
        render::DrawRect(bx + 4.0f, by + boxH - 5.0f, boxW - 8.0f, 1.0f, WithAlpha(INK, chapter * 0.6f));
        SpacedText(column, by + 14.0f, 1.4f, 4.0f, INK, "CHAPTER ONE", chapter);
        const char* title = "RAID ON ISLA PLATANO";
        float titleScale = std::min(1.9f, (boxW - 20.0f) / static_cast<float>(render::TextWidth(1.0f, title)));
        CenteredText(column, by + 38.0f, titleScale, OXBLOOD, title, chapter);
    }

    DrawStatus(time, progress, step, w, h, weaveY, card);
    DrawFilm(time, w, h, opacity);
}

float LoadingScreenMinimumTime()
{
    return LEADER_TIME + CHAPTER_DELAY + CARD_FADE + 2.0f;
}

} // namespace game
