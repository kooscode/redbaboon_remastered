// Environment and effect textures: the terrain's ground and rock detail tiles (normal and luminance), the sea's ripple,
// swell and normal maps and foam, the particle atlas (smoke, fire, sparks, debris), cumulus puffs, cirrus, cloud
// wisps and the blob shadow. Painted for realism (ART_DIRECTION.md): soft volumes lit from above with self-shadowing,
// a little grain everywhere so 16-bit dithering does not band. docs/design.md §7.
#include "content/content.h"
#include "content/noise.h"
#include "content/paint.h"

#include <math.h>

#include <vector>

namespace content {

// --- Float grids

namespace {

// A square grid of floats with wrapping or clamped lookups, for fields that are painted in several passes (height
// then normals, density then light).
struct Grid {
    int size;
    std::vector<float> values;

    explicit Grid(int n) : size(n), values(static_cast<size_t>(n) * n, 0.0f) {}

    float& At(int x, int y)
    {
        return values[static_cast<size_t>(y) * size + x];
    }

    float Wrapped(int x, int y) const
    {
        x = ((x % size) + size) % size;
        y = ((y % size) + size) % size;
        return values[static_cast<size_t>(y) * size + x];
    }

    float Clamped(int x, int y) const
    {
        x = x < 0 ? 0 : (x >= size ? size - 1 : x);
        y = y < 0 ? 0 : (y >= size ? size - 1 : y);
        return values[static_cast<size_t>(y) * size + x];
    }
};

} // namespace

// Fills a grid with f(u, v) at the texel centres.
template <typename F>
static void FillGrid(Grid& grid, F f)
{
    for (int y = 0; y < grid.size; y++) {
        for (int x = 0; x < grid.size; x++)
            grid.At(x, y) = f((x + 0.5f) / grid.size, (y + 0.5f) / grid.size);
    }
}

// Blurs each row with a wrapping box of `radius` texels (running sum): streaks along +u.
static void BlurRows(Grid& grid, int radius)
{
    int n = grid.size;
    std::vector<float> row(static_cast<size_t>(n));
    float scale = 1.0f / (2 * radius + 1);
    for (int y = 0; y < n; y++) {
        float sum = 0.0f;
        for (int k = -radius; k <= radius; k++)
            sum += grid.Wrapped(k, y);
        for (int x = 0; x < n; x++) {
            row[x] = sum * scale;
            sum += grid.Wrapped(x + radius + 1, y) - grid.Wrapped(x - radius, y);
        }
        for (int x = 0; x < n; x++)
            grid.At(x, y) = row[x];
    }
}

// Tangent-space normal map of a wrapping height grid (heights in texels' units times strength): x along +u,
// y along +v, flat = 0x8080FF.
static ImageData NormalMapFromHeights(const Grid& height, float strength)
{
    int n = height.size;
    ImageData image;
    image.width = n;
    image.height = n;
    image.pixels.resize(static_cast<size_t>(n) * n);
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            float dx = (height.Wrapped(x + 1, y) - height.Wrapped(x - 1, y)) * 0.5f * strength;
            float dy = (height.Wrapped(x, y + 1) - height.Wrapped(x, y - 1)) * 0.5f * strength;
            float inv = 1.0f / Sqrt(dx * dx + dy * dy + 1.0f);
            image.pixels[static_cast<size_t>(y) * n + x] =
                PackARGB(0.5f - 0.5f * dx * inv, 0.5f - 0.5f * dy * inv, 0.5f + 0.5f * inv, 1.0f);
        }
    }
    return image;
}

// A small per-texel grain in [-0.5, 0.5], so smooth gradients dither instead of banding in 16-bit colour.
static float Grain(int x, int y, uint32_t seed)
{
    return Hash2(x, y, seed) - 0.5f;
}

// --- Terrain detail

// The terrain's detail tiles (content.h): 512 x 512 texels over 32 m, about 6 cm a texel.
constexpr int DETAIL_SIZE = 512;

// Packs a detail tile: rgb the normal of the height grid (heights in metres, a texel texelU metres along u and texelV
// along v), alpha the luminance (0.5 neutral) clamped to [0.2, 0.8].
static ImageData PackDetail(const Grid& height, const Grid& luminance, float texelU, float texelV)
{
    int n = height.size;
    ImageData image;
    image.width = n;
    image.height = n;
    image.pixels.resize(static_cast<size_t>(n) * n);
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            float dx = (height.Wrapped(x + 1, y) - height.Wrapped(x - 1, y)) * 0.5f / texelU;
            float dy = (height.Wrapped(x, y + 1) - height.Wrapped(x, y - 1)) * 0.5f / texelV;
            float inv = 1.0f / Sqrt(dx * dx + dy * dy + 1.0f);
            float lum = Clamp(luminance.Wrapped(x, y), 0.2f, 0.8f);
            image.pixels[static_cast<size_t>(y) * n + x] =
                PackARGB(0.5f - 0.5f * dx * inv, 0.5f - 0.5f * dy * inv, 0.5f + 0.5f * inv, lum);
        }
    }
    return image;
}

// Height (metres) and luminance of the 32 m ground tile at (u, v) in [0, 1), periodic: grass in tufts of every size
// with blades as fine crests and darker hollows between, thinning out into bare earth in patches with clods,
// cracks, pebbles and a few bedded stones.
static void GroundTile(float u, float v, int x, int y, float& height, float& luminance)
{
    // Where the ground is bare (8 m patches, ragged edges) and how dense the grass is (2 m).
    float bare = SmoothStep(0.56f, 0.72f, Fbm(u * 4.0f, v * 4.0f, 2, 201u, 4) +
                                              0.1f * (ValueNoise(u * 64.0f, v * 64.0f, 203u, 64) - 0.5f));
    float dense = Fbm(u * 16.0f + 3.0f, v * 16.0f, 2, 205u, 16);
    float grass = (1.0f - bare) * SmoothStep(0.25f, 0.6f, dense);
    // Tufts: soft domes of 0.6-1.8 m on a jittered grid, not on every cell, each its own size.
    float t1 = 0.0f;
    float t2 = 0.0f;
    Cellular(u * 28.0f, v * 28.0f, 211u, 28, t1, t2);
    float size = 0.5f + ValueNoise(u * 28.0f, v * 28.0f, 212u, 28);
    float dome = Max(1.0f - t1 / (size * 0.8f), 0.0f);
    float tuft = dome * dome * SmoothStep(0.3f, 0.55f, dense + 0.1f * (size - 1.0f));
    // Blades: thin crests at two scales, longest on the tufts.
    float blade1 = 1.0f - Abs(ValueNoise(u * 384.0f, v * 384.0f, 213u, 384) * 2.0f - 1.0f);
    float blade2 = 1.0f - Abs(ValueNoise(u * 224.0f + 9.0f, v * 224.0f, 215u, 224) * 2.0f - 1.0f);
    float blades = blade1 * blade1 * 0.6f + blade2 * blade2 * 0.4f;
    float grassHeight = (0.22f * tuft + 0.012f * blades * (0.4f + tuft)) * grass;
    // Bare earth: low clods, cracks, pebbles and a few bedded stones.
    float clod = ValueNoise(u * 48.0f, v * 48.0f, 217u, 48);
    float p1 = 0.0f;
    float p2 = 0.0f;
    Cellular(u * 128.0f, v * 128.0f, 219u, 128, p1, p2);
    float pebble = SmoothStep(0.35f, 0.1f, p1) * SmoothStep(0.55f, 0.7f, ValueNoise(u * 32.0f, v * 32.0f, 221u, 32));
    // Stones: the biggest of the pebbles' cells where the stone patches are.
    float s1 = p1;
    float s2 = p2;
    float stone = SmoothStep(0.3f, 0.12f, p1) * SmoothStep(0.72f, 0.8f, ValueNoise(u * 20.0f, v * 20.0f, 225u, 20));
    float crackRidge = 1.0f - Abs(ValueNoise(u * 40.0f, v * 40.0f, 227u, 40) * 2.0f - 1.0f);
    float crack = SmoothStep(0.94f, 0.99f, crackRidge) * bare;
    float earth = 1.0f - grass;
    float earthHeight = (0.03f * clod + 0.012f * pebble) * earth - 0.02f * crack + 0.1f * stone * (0.4f + bare);
    float grit = Grain(x, y, 229u);
    // Swells of the ground 3-5 m across, so the low sun picks out its lie even where the tufts blur together.
    float swell = ValueNoise(u * 8.0f, v * 8.0f, 231u, 8) - 0.5f;
    height = grassHeight + earthHeight + 0.004f * grit + 0.3f * swell;
    // Luminance: blade tips pale, the hollows between tufts dark, earth a little darker and mottled, stones pale.
    float grassTone = 0.4f + 0.14f * tuft + 0.16f * (blades - 0.3f) + 0.22f * (dense - 0.5f);
    float earthTone = 0.36f + 0.1f * (clod - 0.5f) + 0.03f * pebble - 0.14f * crack;
    luminance = Lerp(earthTone, grassTone, grass);
    luminance = Lerp(luminance, 0.5f + 0.06f * (s2 - s1), stone * 0.6f * bare);
    luminance += 0.03f * grit + 0.1f * (ValueNoise(u * 2.0f, v * 2.0f, 233u, 2) - 0.5f) - 0.15f * swell;
}

ImageData MakeTerrainGroundDetail()
{
    Grid height(DETAIL_SIZE);
    Grid luminance(DETAIL_SIZE);
    float mean = 0.0f;
    for (int y = 0; y < DETAIL_SIZE; y++) {
        for (int x = 0; x < DETAIL_SIZE; x++) {
            float h = 0.0f;
            float l = 0.0f;
            GroundTile((x + 0.5f) / DETAIL_SIZE, (y + 0.5f) / DETAIL_SIZE, x, y, h, l);
            height.At(x, y) = h;
            luminance.At(x, y) = l;
            mean += l;
        }
    }
    // Centre the luminance on neutral, so the ground's colour stays the vertex colour on average.
    mean /= static_cast<float>(DETAIL_SIZE * DETAIL_SIZE);
    for (float& l : luminance.values)
        l += 0.5f - mean;
    return PackDetail(height, luminance, 32.0f / DETAIL_SIZE, 32.0f / DETAIL_SIZE);
}

// The rock tile: metres across the face and up it.
constexpr float ROCK_WIDTH = 32.0f;
constexpr float ROCK_HEIGHT = 64.0f;

// Height (metres out of the face) and luminance of the rock face at (u along it, v up), in [0, 1), periodic. Its
// form comes from blocks split by deep vertical joints (cells taller than wide, as a cliff's joints run): each
// block a facet of its own tilt standing out by its own amount, its edges bevelled so they catch the light, the
// joints between dark and deep; finer cracks split the blocks again. Faint beds run through it, shifted from block
// to block (faulted). Bulges, rough fractured surfaces and dark water streaks running down finish it.
static void RockTile(float u, float v, int x, int y, float& height, float& luminance)
{
    // Big blocks: about 3 cells across (11 m) and 3 up (21 m), angular; the coordinates wander so the joints are not
    // ruled lines.
    float wu = u + 0.01f * (ValueNoise(u * 32.0f, v * 32.0f, 241u, 32) - 0.5f);
    float wv = v + 0.01f * (ValueNoise(u * 32.0f + 5.0f, v * 32.0f, 243u, 32) - 0.5f);
    CellHit big = NearestCell(wu * 3.0f, wv * 3.0f, 3, 245u, 0.85f);
    float tiltU = 0.9f * (Hash2(big.cellX, big.cellY, 247u) - 0.5f);
    float tiltV = 0.6f * (Hash2(big.cellX, big.cellY, 249u) - 0.5f);
    float standOut = 1.4f * Hash2(big.cellX, big.cellY, 251u);
    float facet = standOut + tiltU * (wu * 3.0f - big.pointX) * 10.7f + tiltV * (wv * 3.0f - big.pointY) * 21.3f;
    // Chips: smaller angular facets (3.6 x 7 m) breaking each block's face, each its own tilt.
    CellHit chip = NearestCell(wu * 9.0f, wv * 9.0f, 9, 253u, 0.7f);
    float chipU = 0.5f * (Hash2(chip.cellX, chip.cellY, 255u) - 0.5f);
    float chipV = 0.5f * (Hash2(chip.cellX, chip.cellY, 256u) - 0.5f);
    float chipFacet = chipU * (wu * 9.0f - chip.pointX) * 3.6f + chipV * (wv * 9.0f - chip.pointY) * 7.1f;
    float bigEdge = big.f2 - big.f1;                     // 0 on a joint
    // The joint itself: a deep dark slot, open along some stretches and closed along others.
    float open = SmoothStep(0.35f, 0.6f, ValueNoise(u * 12.0f, v * 12.0f, 244u, 12));
    float joint = SmoothStep(0.03f, 0.0f, bigEdge) * open;
    float bevel = 1.0f - (1.0f - SmoothStep(0.0f, 0.08f, bigEdge)) * open; // the edge breaks off toward a joint
    float crack = SmoothStep(0.025f, 0.0f, chip.f2 - chip.f1) *
                  SmoothStep(0.3f, 0.6f, Hash2(chip.cellX, chip.cellY, 254u));
    // Faint beds, shifted by each block's fault.
    float bedPhase = v * 16.0f + 0.6f * Hash2(big.cellX, big.cellY, 257u) +
                     0.15f * (Fbm(u * 4.0f, v * 4.0f, 2, 259u, 4) - 0.5f);
    float bed = 1.0f - Abs((bedPhase - Floor(bedPhase)) * 2.0f - 1.0f);
    float beds = SmoothStep(0.8f, 0.95f, bed);
    float bulge = ValueNoise(u * 3.0f, v * 3.0f, 261u, 3) - 0.5f;
    float rough = Fbm(u * 48.0f, v * 48.0f, 2, 263u, 48) - 0.5f;
    height = (facet + chipFacet) * (0.3f + 0.7f * bevel) - 1.0f * joint - 0.15f * crack - 0.04f * beds +
             0.4f * bulge + 0.1f * rough + 0.004f * Grain(x, y, 265u);
    // Luminance: a tone per block, dark joints and cracks (cavities), faint beds, dark and stained streaks running
    // down from the blocks' tops.
    float tone = 0.5f + 0.03f * (Hash2(big.cellX, big.cellY, 267u) - 0.5f) +
                 0.02f * (Hash2(chip.cellX, chip.cellY, 268u) - 0.5f);
    float streak = SmoothStep(0.55f, 0.8f, ValueNoise(u * 64.0f, 0.5f, 269u, 64)) *
                   SmoothStep(0.3f, 0.8f, ValueNoise(u * 8.0f, v * 8.0f, 271u, 8));
    luminance = tone + 0.07f * rough + 0.05f * bulge - 0.16f * joint - 0.08f * crack + 0.03f * beds - 0.1f * streak -
                0.04f * (1.0f - bevel) + 0.03f * Grain(x, y, 273u);
}

ImageData MakeTerrainRockDetail()
{
    Grid height(DETAIL_SIZE);
    Grid luminance(DETAIL_SIZE);
    float mean = 0.0f;
    for (int y = 0; y < DETAIL_SIZE; y++) {
        for (int x = 0; x < DETAIL_SIZE; x++) {
            float h = 0.0f;
            float l = 0.0f;
            RockTile((x + 0.5f) / DETAIL_SIZE, (y + 0.5f) / DETAIL_SIZE, x, y, h, l);
            height.At(x, y) = h;
            luminance.At(x, y) = l;
            mean += l;
        }
    }
    mean /= static_cast<float>(DETAIL_SIZE * DETAIL_SIZE);
    for (float& l : luminance.values)
        l += 0.5f - mean;
    return PackDetail(height, luminance, ROCK_WIDTH / DETAIL_SIZE, ROCK_HEIGHT / DETAIL_SIZE);
}

// --- Sea

constexpr int SEA_SIZE = 256;

// Wind waves on the 32 m sea tile: a spectrum of directional waves with whole wave numbers (so the tile wraps),
// from every direction but strongest along the wind (+u), with sharpened crests, chop and fine ripples.
static void SeaHeights(Grid& height)
{
    constexpr int WAVES = 24;
    float kx[WAVES];
    float ky[WAVES];
    float amp[WAVES];
    float phase[WAVES];
    Rng rng(0x5EA5EAu);
    for (int i = 0; i < WAVES; i++) {
        float k = 2.0f + i * 0.9f + rng.Range(0.0f, 1.5f);
        float a = rng.Range(-PI, PI);
        kx[i] = Floor(FastCos(a) * k + 0.5f);
        ky[i] = Floor(FastSin(a) * k + 0.5f);
        if (kx[i] == 0.0f && ky[i] == 0.0f)
            kx[i] = 1.0f;
        amp[i] = (0.3f + 0.7f * FastCos(a) * FastCos(a)) / FastPow(k, 1.35f);
        phase[i] = rng.Range(0.0f, 2.0f * PI);
    }
    FillGrid(height, [&](float u, float v) {
        float h = 0.0f;
        for (int i = 0; i < WAVES; i++) {
            float s = FastSin(2.0f * PI * (kx[i] * u + ky[i] * v) + phase[i]);
            // Sharper crests and flatter troughs.
            h += amp[i] * (s - 0.35f * s * s);
        }
        h += 0.3f * (Fbm(u * 8.0f, v * 8.0f, 3, 213u, 8) - 0.5f);
        h += 0.06f * (Fbm(u * 24.0f, v * 24.0f, 2, 215u, 24) - 0.5f);
        return h;
    });
}

ImageData MakeSeaNormalMap()
{
    Grid height(SEA_SIZE);
    SeaHeights(height);
    return NormalMapFromHeights(height, 9.0f);
}

// Water texel: brightness (around 0.78) and alpha (around 0.76) of the 32 m ripple tile, from the wave slopes:
// faces toward the sun brighter, troughs darker, a few small breaking crests.
static ImageData WaterImage(float k)
{
    Grid height(SEA_SIZE);
    SeaHeights(height);
    Canvas canvas(SEA_SIZE, SEA_SIZE, Hex(0xFFFFFF));
    for (int y = 0; y < SEA_SIZE; y++) {
        for (int x = 0; x < SEA_SIZE; x++) {
            float h = height.At(x, y);
            float slope = (height.Wrapped(x + 1, y) - height.Wrapped(x - 1, y)) * 0.6f +
                          (height.Wrapped(x, y + 1) - height.Wrapped(x, y - 1)) * 0.3f;
            float crest = SmoothStep(0.55f, 0.85f, h) * SmoothStep(0.55f, 0.8f,
                                                                     ValueNoise(x / 16.0f, y / 16.0f, 217u, 16));
            float b = 0.78f + 3.0f * slope + 0.1f * h + 0.012f * Grain(x, y, 219u);
            b = Clamp(b, 0.55f, 1.0f);
            Color c = {b * 0.9f, b * 0.97f, b, 0.76f + 0.06f * h};
            c = Mix(c, Color{1.0f, 1.0f, 1.0f, 0.9f}, crest * 0.45f);
            canvas.At(x, y) = Color{c.r * k, c.g * k, c.b * k, Clamp(c.a, 0.6f, 0.95f)};
        }
    }
    return canvas.ToImage();
}

ImageData MakeSeaTexture()
{
    // The ripples re-centred on mid grey for the 2x detail path (alpha unchanged).
    return WaterImage(0.5f / 0.8f);
}

ImageData MakeSeaDetailTexture()
{
    // The sea's second layer: long swells and wind streaks on a large tile (meant for ~160 m), mid grey +-12 %,
    // so the 32 m ripple tile does not repeat visibly from altitude.
    constexpr int SIZE = 256;
    Grid streaks(SIZE);
    FillGrid(streaks, [](float u, float v) {
        return ValueNoise(u * 64.0f, v * 64.0f, 223u, 64);
    });
    BlurRows(streaks, 10);
    Canvas canvas(SIZE, SIZE, Hex(0x808080));
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float u = (x + 0.5f) / SIZE;
            float v = (y + 0.5f) / SIZE;
            float swell = Fbm(u * 4.0f, v * 4.0f, 4, 221u, 4);
            float crest = SmoothStep(0.72f, 1.0f, RidgedFbm(u * 6.0f + 0.05f * swell, v * 6.0f, 2, 227u, 6));
            float g = 0.5f * (1.0f + 0.16f * (swell - 0.5f) + 0.16f * (streaks.At(x, y) - 0.5f) + 0.08f * crest -
                              0.02f + 0.02f * Grain(x, y, 229u));
            canvas.At(x, y) = Color{g, g, g, 1.0f};
        }
    }
    return canvas.ToImage();
}

ImageData MakeFoamTexture()
{
    // Foam and whitecaps on a wrapping tile: a lacy network of bubbles (the borders of warped cells) gathered in
    // patches and drawn out along the wind, dense cores where the patches peak. White with the foam in alpha.
    constexpr int SIZE = 256;
    Grid foam(SIZE);
    FillGrid(foam, [](float u, float v) {
        float wu = u + 0.04f * (Fbm(u * 6.0f, v * 6.0f, 2, 231u, 6) - 0.5f);
        float wv = v + 0.04f * (Fbm(u * 6.0f + 5.0f, v * 6.0f, 2, 233u, 6) - 0.5f);
        float f1 = 0.0f;
        float f2 = 0.0f;
        Cellular(wu * 14.0f, wv * 14.0f, 235u, 14, f1, f2);
        float lace = SmoothStep(0.16f, 0.02f, f2 - f1);
        float b1 = 0.0f;
        float b2 = 0.0f;
        Cellular(wu * 48.0f, wv * 48.0f, 237u, 48, b1, b2);
        float bubbles = SmoothStep(0.12f, 0.03f, b2 - b1);
        float patch = Fbm(u * 4.0f, v * 4.0f, 3, 239u, 4);
        float cover = SmoothStep(0.42f, 0.72f, patch);
        float core = SmoothStep(0.62f, 0.82f, patch);
        return Clamp(cover * (0.75f * lace + 0.45f * bubbles) + core * 0.8f, 0.0f, 1.0f);
    });
    BlurRows(foam, 2);
    Canvas canvas(SIZE, SIZE, Color{1.0f, 1.0f, 1.0f, 0.0f});
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float a = foam.At(x, y);
            float shade = 0.9f + 0.1f * a + 0.02f * Grain(x, y, 241u);
            canvas.At(x, y) = Color{shade * 0.96f, shade * 0.99f, shade, Clamp(a * 1.1f, 0.0f, 1.0f)};
        }
    }
    return canvas.ToImage();
}

// --- Particles

constexpr int CELL = 64;

// Density of a billowing puff in a cell (p in -1..1): overlapping round billows, eroded by noise at the rim, zero
// at the cell's border.
static float PuffDensity(float px, float py, const Vec2* billows, const float* radii, int count, uint32_t seed,
                         float roughness, float falloff)
{
    float d = 0.0f;
    for (int i = 0; i < count; i++) {
        float dx = (px - billows[i].x) / radii[i];
        float dy = (py - billows[i].y) / radii[i];
        float q = dx * dx + dy * dy;
        if (q < 4.0f)
            d += FastExp(-q * falloff);
    }
    float n = Fbm(px * 3.0f + seed * 0.37f, py * 3.0f, 4, seed);
    float r = Sqrt(px * px + py * py);
    d = d * (1.0f + roughness * (n - 0.5f) * 2.0f) - roughness * 0.35f * (1.0f - n);
    return Max(d, 0.0f) * SmoothStep(1.0f, 0.82f, r);
}

// Light reaching each texel of a density grid from a direction (texels per step), through the density in between:
// exp(-absorb * density along the ray).
static void MarchLight(const Grid& density, Grid& light, float stepX, float stepY, int steps, float absorb)
{
    int n = density.size;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            float sum = 0.0f;
            float fx = static_cast<float>(x);
            float fy = static_cast<float>(y);
            for (int s = 1; s <= steps; s++) {
                fx += stepX;
                fy += stepY;
                sum += density.Clamped(static_cast<int>(fx + 0.5f), static_cast<int>(fy + 0.5f));
            }
            light.At(x, y) = FastExp(-absorb * sum);
        }
    }
}

// Random billows of a puff: a few large ones around the centre and smaller ones on top.
static int MakeBillows(Rng& rng, Vec2* billows, float* radii, int count, float spread, float lift)
{
    for (int i = 0; i < count; i++) {
        float a = rng.Range(0.0f, 2.0f * PI);
        float r = rng.Range(0.0f, spread) * (i == 0 ? 0.2f : 1.0f);
        billows[i] = Vec2{FastCos(a) * r, FastSin(a) * r * 0.85f - lift * rng.Uniform()};
        radii[i] = rng.Range(0.22f, 0.36f) * (i < 3 ? 1.3f : 1.0f);
    }
    return count;
}

// Smoke puff: billowing volume, lit from above with self-shadowing (bright tops, darker base and core), white-grey
// so it can be tinted from white steam to black oil smoke; alpha from the density.
static void PaintSmoke(Canvas& canvas, int cx, int cy, uint32_t seed)
{
    Rng rng(seed);
    Vec2 billows[14];
    float radii[14];
    int count = MakeBillows(rng, billows, radii, 14, 0.5f, 0.05f);
    for (int i = 0; i < count; i++)
        radii[i] *= 0.85f;
    Grid density(CELL);
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            // The puff fills most of the cell.
            float px = ((x + 0.5f) / CELL * 2.0f - 1.0f) * 0.72f;
            float py = ((y + 0.5f) / CELL * 2.0f - 1.0f) * 0.72f;
            density.At(x, y) = 0.6f * PuffDensity(px, py, billows, radii, count, seed, 0.6f, 2.0f);
        }
    }
    // Light is absorbed by the puff's opacity (the dense core does not go black).
    Grid opacity(CELL);
    for (size_t i = 0; i < density.values.size(); i++)
        opacity.values[i] = SmoothStep(0.03f, 0.75f, density.values[i]);
    Grid light(CELL);
    MarchLight(opacity, light, -0.6f, -1.2f, 18, 0.11f);
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            float d = density.At(x, y);
            float py = (y + 0.5f) / CELL * 2.0f - 1.0f;
            // Each billow rounds toward the light: the density's slope as a surface normal.
            float gx = density.Clamped(x + 2, y) - density.Clamped(x - 2, y);
            float gy = density.Clamped(x, y + 2) - density.Clamped(x, y - 2);
            float round = Clamp((gx * 0.4f + gy * 0.9f) * 1.6f, -0.5f, 0.5f);
            float l = 0.3f + 0.6f * light.At(x, y) + 0.3f * round - 0.08f * py + 0.03f * Grain(x, y, seed);
            l = Clamp(l, 0.28f, 1.0f);
            float a = SmoothStep(0.03f, 0.75f, d);
            canvas.At(cx + x, cy + y) = Color{l * 0.98f, l * 0.97f, l * 0.96f, a};
        }
    }
}

// Flame colour for a temperature in 0..1: dark red, orange, yellow, a pale core.
static Color FlameColor(float t)
{
    Color c = Mix(Hex(0x5A0E02), Hex(0xE04A0C), SmoothStep(0.0f, 0.35f, t));
    c = Mix(c, Hex(0xFF9A2A), SmoothStep(0.3f, 0.6f, t));
    c = Mix(c, Hex(0xFFE7A8), SmoothStep(0.72f, 0.98f, t));
    return c;
}

// Fire, frames 0 (fresh: a dense, white-hot turbulent ball) to 3 (cooling: larger, red, broken by dark smoke lanes).
// For additive blending: the colour times alpha is what is added.
static void PaintFire(Canvas& canvas, int cx, int cy, int frame)
{
    Rng rng(301u + frame * 31u);
    Vec2 billows[10];
    float radii[10];
    int count = MakeBillows(rng, billows, radii, 10, 0.3f + frame * 0.06f, 0.15f);
    float age = frame / 3.0f;
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            float px = ((x + 0.5f) / CELL * 2.0f - 1.0f) * 0.8f;
            float py = ((y + 0.5f) / CELL * 2.0f - 1.0f) * 0.8f;
            // Turbulence: the lookup is warped by noise that streams upward.
            float wx = px + 0.25f * (Fbm(px * 2.5f, py * 2.5f + frame * 0.8f, 3, 311u) - 0.5f);
            float wy = py + 0.25f * (Fbm(px * 2.5f + 7.0f, py * 2.5f + frame * 0.8f, 3, 313u) - 0.5f);
            float d = 0.3f * PuffDensity(wx, wy, billows, radii, count, 317u + frame, 0.8f + 0.3f * age, 1.6f);
            float flicker = Fbm(px * 6.0f + frame * 2.3f, py * 6.0f + frame * 1.1f, 4, 323u);
            float lanes = SmoothStep(0.5f, 0.72f, Fbm(px * 5.0f, py * 5.0f - frame, 3, 319u)) * (0.2f + age);
            float body = SmoothStep(0.0f, 0.25f, d);
            float heat = d * (1.0f - 0.45f * age) + 0.55f * (flicker - 0.5f) * body - lanes * 0.3f;
            heat = Clamp(heat, 0.0f, 1.0f);
            Color c = FlameColor(heat);
            float grain = 1.0f + 0.04f * Grain(x, y, 321u + frame);
            c = Shade(c, grain);
            c.a = SmoothStep(0.02f, 0.6f, heat) * SmoothStep(0.8f, 0.68f, Sqrt(px * px + py * py));
            canvas.At(cx + x, cy + y) = c;
        }
    }
}

// Spark: a white-hot point with a short soft streak and a faint cross glint (additive).
static void PaintSpark(Canvas& canvas, int cx, int cy)
{
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            float px = (x + 0.5f) / CELL * 2.0f - 1.0f;
            float py = (y + 0.5f) / CELL * 2.0f - 1.0f;
            float core = FastExp(-(px * px + py * py) * 60.0f);
            float streak = FastExp(-px * px * 3.0f - py * py * 220.0f) * 0.7f;
            float cross = FastExp(-px * px * 400.0f - py * py * 6.0f) * 0.35f;
            float halo = FastExp(-(px * px + py * py) * 9.0f) * 0.35f;
            float a = Clamp(core + streak + cross + halo, 0.0f, 1.0f);
            Color c = Mix(Hex(0xFF8A20), Hex(0xFFF4D8), Clamp(core * 1.5f + streak * 0.5f, 0.0f, 1.0f));
            c.a = a * SmoothStep(1.0f, 0.85f, Max(Abs(px), Abs(py)));
            canvas.At(cx + x, cy + y) = c;
        }
    }
}

// Flash: a blinding core, an irregular star of short broad rays (a muzzle or explosion flash) and a warm halo.
static void PaintFlash(Canvas& canvas, int cx, int cy)
{
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            float px = (x + 0.5f) / CELL * 2.0f - 1.0f;
            float py = (y + 0.5f) / CELL * 2.0f - 1.0f;
            float r = Sqrt(px * px + py * py);
            float ang = FastAtan2(py, px);
            // Seven rays of uneven length.
            float ray = FastPow(Abs(FastCos(ang * 3.5f)), 6.0f);
            float len = 0.55f + 0.35f * ValueNoise(ang * 1.1f + 4.0f, 0.5f, 331u);
            float rays = ray * SmoothStep(len, 0.0f, r);
            float core = FastExp(-r * r * 14.0f);
            float halo = FastExp(-r * r * 4.0f) * 0.5f;
            float a = Clamp(core + rays * 0.9f + halo, 0.0f, 1.0f) * SmoothStep(1.0f, 0.85f, r);
            Color c = Mix(Hex(0xFF9A3A), Hex(0xFFF8E8), Clamp(core * 1.4f + rays * 0.3f, 0.0f, 1.0f));
            c.a = a;
            canvas.At(cx + x, cy + y) = c;
        }
    }
}

// Embers: a loose cluster of glowing specks of different sizes and heat (additive).
static void PaintEmbers(Canvas& canvas, int cx, int cy)
{
    constexpr int EMBERS = 14;
    Vec2 at[EMBERS];
    float size[EMBERS];
    float heat[EMBERS];
    Rng rng(341u);
    for (int i = 0; i < EMBERS; i++) {
        float a = rng.Range(0.0f, 2.0f * PI);
        float r = 0.65f * rng.Uniform();
        at[i] = Vec2{FastCos(a) * r, FastSin(a) * r * 0.8f};
        size[i] = rng.Range(0.03f, 0.08f);
        heat[i] = rng.Range(0.3f, 1.0f);
    }
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            float px = (x + 0.5f) / CELL * 2.0f - 1.0f;
            float py = (y + 0.5f) / CELL * 2.0f - 1.0f;
            float a = 0.0f;
            float t = 0.0f;
            for (int i = 0; i < EMBERS; i++) {
                float dx = px - at[i].x;
                float dy = py - at[i].y;
                float g = FastExp(-(dx * dx + dy * dy) / (size[i] * size[i]));
                a += g;
                t = Max(t, g * heat[i]);
            }
            Color c = FlameColor(0.3f + 0.7f * t);
            c.a = Clamp(a, 0.0f, 1.0f);
            canvas.At(cx + x, cy + y) = c;
        }
    }
}

// Shapes drawn with a painter over a transparent cell (p in -scale..scale, aa = one texel).
template <typename F>
static void PaintCell(Canvas& canvas, int cx, int cy, float scale, F paint)
{
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            Vec2 p = {((x + 0.5f) / CELL * 2.0f - 1.0f) * scale, ((y + 0.5f) / CELL * 2.0f - 1.0f) * scale};
            Color c = canvas.At(cx + x, cy + y);
            canvas.At(cx + x, cy + y) = paint(c, p, 2.0f * scale / CELL);
        }
    }
}

// A torn piece of painted sheet metal: a jagged polygon, chipped paint over bare and scorched steel, a bright
// sheared edge on the lit side and a rivet line.
static Color PaintMetalShard(Color c, Vec2 p, float aa, uint32_t seed, uint32_t paint)
{
    constexpr int POINTS = 11;
    Vec2 poly[POINTS];
    Rng rng(seed);
    for (int i = 0; i < POINTS; i++) {
        float a = i * 2.0f * PI / POINTS + rng.Range(-0.15f, 0.15f);
        float r = (i % 2 == 0 ? rng.Range(0.55f, 0.85f) : rng.Range(0.25f, 0.5f)) * (i < 4 ? 1.0f : 0.85f);
        poly[i] = Vec2{FastCos(a) * r, FastSin(a) * r * 0.75f};
    }
    float d = SdPolygon(p, poly, POINTS);
    if (d > aa)
        return c;
    float n = Fbm(p.x * 6.0f, p.y * 6.0f, 3, seed + 1u);
    Color steel = Mix(Hex(0x3A3836), Hex(0x6E6A64), n);
    Color painted = Shade(Hex(paint), 0.8f + 0.3f * n);
    float chip = SmoothStep(0.55f, 0.62f, Fbm(p.x * 4.0f + 3.0f, p.y * 4.0f, 3, seed + 2u));
    Color m = Mix(painted, steel, chip);
    // Scorch toward one end, scratches, the sheared edge lit from the top-left.
    m = Shade(m, 1.0f - 0.45f * SmoothStep(-0.2f, 0.7f, p.x + p.y * 0.3f));
    float scratch = SmoothStep(0.97f, 1.0f, 1.0f - Abs(ValueNoise(p.x * 14.0f, p.y * 2.0f, seed + 3u) * 2.0f - 1.0f));
    m = Mix(m, Hex(0xA8A49C), scratch * 0.5f);
    float edge = SmoothStep(-0.07f, -0.01f, d);
    float lit = Clamp(0.5f - p.x - p.y, 0.0f, 1.0f);
    m = Mix(m, Hex(0xC8C4BC), edge * lit);
    m = Mix(m, Hex(0x161412), edge * (1.0f - lit) * 0.8f);
    for (int k = 0; k < 4; k++) {
        Vec2 rivet = {-0.35f + k * 0.2f, -0.12f + k * 0.03f};
        float rd = SdCircle(p, rivet, 0.035f);
        m = Over(m, Hex(0x24221F), Coverage(rd, aa));
        m = Over(m, Hex(0x8A867E), Coverage(SdCircle(p, Vec2{rivet.x - 0.01f, rivet.y - 0.01f}, 0.015f), aa));
    }
    m.a = 1.0f;
    return Over(c, m, Coverage(d, aa));
}

// A splinter of weathered planking: a long wedge with ragged, fibrous ends, grain and a painted face.
static Color PaintSplinter(Color c, Vec2 p, float aa)
{
    Vec2 q = {p.x * 0.96f - p.y * 0.28f, p.x * 0.28f + p.y * 0.96f};
    float halfWidth = 0.16f * (1.0f - 0.3f * q.x);
    float fibres = 0.12f * ValueNoise(q.y * 40.0f, 0.5f, 351u) + 0.08f * Abs(FastSin(q.y * 31.0f));
    float d = Max(Abs(q.y) - halfWidth, Abs(q.x) - (0.82f - fibres));
    if (d > aa)
        return c;
    float grain = 0.5f + 0.5f * FastSin(q.y * 70.0f + 6.0f * ValueNoise(q.x * 3.0f, q.y * 8.0f, 353u));
    Color wood = Mix(Hex(0x5A3E26), Hex(0x9A7650), grain * 0.7f + 0.3f * ValueNoise(q.x * 8.0f, q.y * 8.0f, 355u));
    // Old paint on one face, broken off at the ends.
    float paint = SmoothStep(0.0f, -0.02f, q.y) * SmoothStep(0.62f, 0.5f, Abs(q.x));
    wood = Mix(wood, Hex(0x5A6A52), paint * 0.7f);
    wood = Shade(wood, 1.0f - 0.35f * SmoothStep(-0.04f, 0.0f, d));
    wood.a = 1.0f;
    return Over(c, wood, Coverage(d, aa));
}

ImageData MakeParticleAtlas()
{
    Canvas canvas(256, 256, Color{1.0f, 1.0f, 1.0f, 0.0f});
    for (int i = 0; i < 4; i++)
        PaintSmoke(canvas, i * CELL, 0, 401u + i * 13u);
    for (int i = 0; i < 4; i++)
        PaintFire(canvas, i * CELL, CELL, i);
    PaintSpark(canvas, 0, 2 * CELL);
    PaintFlash(canvas, CELL, 2 * CELL);
    PaintEmbers(canvas, 2 * CELL, 2 * CELL);
    for (int y = 0; y < CELL; y++) {
        for (int x = 0; x < CELL; x++) {
            float px = (x + 0.5f) / CELL * 2.0f - 1.0f;
            float py = (y + 0.5f) / CELL * 2.0f - 1.0f;
            float r2 = px * px + py * py;
            float glow = Clamp(FastExp(-r2 * 5.0f) * (1.0f - r2), 0.0f, 1.0f);
            canvas.At(3 * CELL + x, 2 * CELL + y) = Color{1.0f, 1.0f, 1.0f, glow};
        }
    }
    PaintCell(canvas, 0, 3 * CELL, 1.0f, [](Color c, Vec2 p, float aa) {
        return PaintMetalShard(c, p, aa, 361u, 0x4A4F3A);
    });
    PaintCell(canvas, CELL, 3 * CELL, 1.0f, [](Color c, Vec2 p, float aa) {
        return PaintMetalShard(c, Vec2{p.y, -p.x}, aa, 367u, 0x6A1A16);
    });
    PaintCell(canvas, 2 * CELL, 3 * CELL, 1.0f, [](Color c, Vec2 p, float aa) {
        return PaintMetalShard(c, Vec2{p.x * 1.3f, p.y * 0.8f}, aa * 1.3f, 373u, 0x5A5E62);
    });
    PaintCell(canvas, 3 * CELL, 3 * CELL, 1.0f, [](Color c, Vec2 p, float aa) {
        return PaintSplinter(c, p, aa);
    });
    return canvas.ToImage();
}

// --- Clouds

// Cumulus colours: sunlit tops, the shaded grey-blue base, and the warm rim where thin edges catch the low sun.
constexpr uint32_t CLOUD_LIT = 0xFFFBF2;
constexpr uint32_t CLOUD_SHADE = 0x7D8898;
constexpr uint32_t CLOUD_RIM = 0xFFE6C4;

ImageData MakeCloudTexture()
{
    // Four cumulus puffs in a 2 x 2 atlas (128 x 128 each): heaped cauliflower billows on a flat base, edges frayed
    // into wisps by noise, lit from above with self-shadowing (bright tops, grey undersides). Alpha from density.
    constexpr int SIZE = 256;
    constexpr int FRAME = 128;
    constexpr int BILLOWS = 28;
    Canvas canvas(SIZE, SIZE, Color{1.0f, 1.0f, 1.0f, 0.0f});
    for (int f = 0; f < 4; f++) {
        Rng rng(901u + f * 77u);
        Vec2 billows[BILLOWS];
        float radii[BILLOWS];
        for (int i = 0; i < BILLOWS; i++) {
            // Big billows low and wide, smaller ones heaped higher toward the middle.
            float x = rng.Range(-0.68f, 0.68f);
            float tall = 1.0f - Abs(x) * 1.2f;
            billows[i] = Vec2{x, 0.3f - rng.Range(0.0f, 0.75f) * Max(tall, 0.12f)};
            radii[i] = rng.Range(0.1f, 0.22f) * (1.15f - Abs(x) * 0.5f);
        }
        Grid density(FRAME);
        for (int y = 0; y < FRAME; y++) {
            for (int x = 0; x < FRAME; x++) {
                float px = (x + 0.5f) / FRAME * 2.0f - 1.0f;
                float py = (y + 0.5f) / FRAME * 2.0f - 1.0f;
                float d = 0.0f;
                for (int i = 0; i < BILLOWS; i++) {
                    float dx = (px - billows[i].x) / radii[i];
                    float dy = (py - billows[i].y) / radii[i];
                    float q = dx * dx + dy * dy;
                    if (q < 5.0f)
                        d += FastExp(-q * 2.2f);
                }
                // A flat, soft base and frayed edges.
                d *= SmoothStep(0.5f, 0.34f, py);
                float n = Fbm(px * 4.0f + f * 5.0f, py * 4.0f, 5, 907u + f);
                d = d * (0.55f + 0.9f * n) - 0.18f * (1.0f - n);
                d *= SmoothStep(0.98f, 0.8f, Max(Abs(px), Abs(py)));
                density.At(x, y) = Max(d, 0.0f);
            }
        }
        Grid opacity(FRAME);
        for (size_t i = 0; i < density.values.size(); i++)
            opacity.values[i] = Clamp(1.0f - FastExp(-density.values[i] * 3.0f), 0.0f, 1.0f);
        Grid light(FRAME);
        MarchLight(opacity, light, -0.8f, -1.8f, 24, 0.07f);
        int ox = (f % 2) * FRAME;
        int oy = (f / 2) * FRAME;
        for (int y = 0; y < FRAME; y++) {
            for (int x = 0; x < FRAME; x++) {
                float d = density.At(x, y);
                float py = (y + 0.5f) / FRAME * 2.0f - 1.0f;
                float gx = density.Clamped(x + 2, y) - density.Clamped(x - 2, y);
                float gy = density.Clamped(x, y + 2) - density.Clamped(x, y - 2);
                float round = Clamp((gx * 0.4f + gy * 0.9f) * 0.8f, -0.3f, 0.3f);
                float l = light.At(x, y) * 1.15f + round - 0.25f * SmoothStep(0.0f, 0.4f, py);
                l = Clamp(l, 0.0f, 1.0f);
                Color c = Mix(Hex(CLOUD_SHADE), Hex(CLOUD_LIT), l);
                // Thin edges glow warm in the low sun.
                c = Mix(c, Hex(CLOUD_RIM), SmoothStep(0.3f, 0.02f, d) * l * 0.3f);
                c = Shade(c, 1.0f + 0.02f * Grain(x, y, 911u + f));
                c.a = Clamp(1.0f - FastExp(-d * 3.0f), 0.0f, 1.0f);
                canvas.At(ox + x, oy + y) = c;
            }
        }
    }
    return canvas.ToImage();
}

ImageData MakeCirrusTexture()
{
    // High ice cloud on a wrapping tile: fine hooked streaks combed along +u (noise smeared along the rows, its rows
    // bent by a wave), in drifts with clear sky between. White, the cloud in alpha.
    constexpr int SIZE = 256;
    Grid streaks(SIZE);
    FillGrid(streaks, [](float u, float v) {
        float bend = 0.04f * FastSin(2.0f * PI * (u * 2.0f + v)) + 0.02f * FastSin(2.0f * PI * u * 5.0f);
        float wv = v + bend;
        return Fbm(u * 32.0f, wv * 32.0f, 3, 251u, 32);
    });
    BlurRows(streaks, 22);
    Canvas canvas(SIZE, SIZE, Color{1.0f, 1.0f, 1.0f, 0.0f});
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float u = (x + 0.5f) / SIZE;
            float v = (y + 0.5f) / SIZE;
            float drift = SmoothStep(0.38f, 0.7f, Fbm(u * 3.0f, v * 3.0f, 3, 253u, 3));
            float s = SmoothStep(0.44f, 0.62f, streaks.At(x, y));
            float a = Clamp(s * drift * 0.85f, 0.0f, 1.0f);
            float shade = 0.94f + 0.06f * s + 0.015f * Grain(x, y, 255u);
            canvas.At(x, y) = Color{shade, shade, Min(shade * 1.02f, 1.0f), a};
        }
    }
    return canvas.ToImage();
}

ImageData MakeCloudWispTexture()
{
    // One soft streak of cloud (for vapour rushing past at canopy height): a long frayed lens of smeared noise,
    // densest along its middle, fading out at the ends and the edges. White-grey, alpha.
    constexpr int SIZE = 128;
    Grid streaks(SIZE);
    FillGrid(streaks, [](float u, float v) {
        return Fbm(u * 8.0f, v * 8.0f, 4, 261u, 8);
    });
    BlurRows(streaks, 9);
    Canvas canvas(SIZE, SIZE, Color{1.0f, 1.0f, 1.0f, 0.0f});
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float px = (x + 0.5f) / SIZE * 2.0f - 1.0f;
            float py = (y + 0.5f) / SIZE * 2.0f - 1.0f;
            float centre = 0.12f * FastSin(px * 2.4f);
            float lens = SmoothStep(0.5f, 0.0f, Abs(py - centre) / (1.0f - px * px * 0.7f)) *
                         SmoothStep(1.0f, 0.55f, Abs(px));
            float s = streaks.At(x, y);
            float a = Clamp(lens * (0.3f + 1.2f * (s - 0.35f)), 0.0f, 1.0f) * 0.8f;
            float shade = 0.86f + 0.14f * (1.0f - py * 0.5f) * s + 0.015f * Grain(x, y, 263u);
            canvas.At(x, y) = Color{shade, shade, Min(shade * 1.02f, 1.0f), a};
        }
    }
    return canvas.ToImage();
}

// --- Blob shadow

ImageData MakeOvercastTexture()
{
    // The underside of a cloud deck seen from below: billows (rounded cells of fractal noise) darker at their bases
    // and lighter where the deck thins between them, rolls drawn out along +u by the wind, and a few rifts where the
    // deck is thin. Grey (the game tints it for the light), the density in alpha, a little grain for the dither.
    constexpr int SIZE = 256;
    Grid billows(SIZE);
    FillGrid(billows, [](float u, float v) {
        float roll = 0.06f * FastSin(2.0f * PI * (v * 3.0f + u));
        return Fbm(u * 6.0f + roll, v * 6.0f, 5, 311u, 6);
    });
    BlurRows(billows, 3);
    Canvas canvas(SIZE, SIZE, Color{0.6f, 0.6f, 0.6f, 0.0f});
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float u = (x + 0.5f) / SIZE;
            float v = (y + 0.5f) / SIZE;
            float b = billows.At(x, y);
            float rift = SmoothStep(0.30f, 0.22f, Fbm(u * 3.0f, v * 3.0f, 3, 313u, 3));
            float density = Clamp(SmoothStep(0.25f, 0.6f, b) * (1.0f - 0.8f * rift) + 0.25f, 0.0f, 1.0f);
            float shade = 0.52f + 0.38f * SmoothStep(0.65f, 0.3f, b) + 0.02f * Grain(x, y, 317u);
            canvas.At(x, y) = Color{shade, shade, Min(shade * 1.03f, 1.0f), density};
        }
    }
    return canvas.ToImage();
}

ImageData MakeRainCurtainTexture()
{
    // A rain shaft far off: fine vertical streaks (noise smeared down the columns) in drifts across u, densest a
    // little below the top and fading out toward the ground and at the sides. White, alpha.
    constexpr int WIDTH = 64;
    constexpr int HEIGHT = 128;
    Canvas canvas(WIDTH, HEIGHT, Color{1.0f, 1.0f, 1.0f, 0.0f});
    for (int y = 0; y < HEIGHT; y++) {
        for (int x = 0; x < WIDTH; x++) {
            float u = (x + 0.5f) / WIDTH;
            float v = (y + 0.5f) / HEIGHT;
            float lean = u + v * 0.08f;
            float streaks = Fbm(lean * 24.0f, v * 2.0f, 3, 331u, 24);
            float drift = Fbm(lean * 3.0f, v * 0.7f, 2, 337u, 3);
            float sides = SmoothStep(0.0f, 0.22f, u) * SmoothStep(1.0f, 0.78f, u);
            float body = SmoothStep(0.0f, 0.18f, v) * SmoothStep(1.0f, 0.45f, v);
            float a = Clamp((0.35f + 0.65f * streaks) * (0.5f + 0.5f * drift) * sides * body, 0.0f, 1.0f);
            canvas.At(x, y) = Color{0.92f, 0.94f, 0.97f, a};
        }
    }
    return canvas.ToImage();
}

// How far inside a lens drop's outline a point is (0 at the outline, 1 at its middle; negative outside), the
// outline's half-width at the point's height, and how low on the drop it is (0 top .. 1 bottom): down = -1 .. 1 from
// the top of the frame to its bottom, across = -1 .. 1.
static float DropInside(bool teardrop, float down, float across, float& lower)
{
    if (!teardrop) {
        // A bead: round, a little flattened and heavier below.
        float y = down > 0.0f ? down * 1.15f : down;
        float r = Sqrt(across * across + y * y) / 0.9f;
        lower = Clamp(down * 0.5f + 0.5f, 0.0f, 1.0f);
        return 1.0f - r;
    }
    // A teardrop, its frame twice as long as wide: the round head at the bottom (a circle as wide as the frame, in
    // units of the drop's radius along), the tail tapering up to a point.
    float along = down * 2.0f;
    float head = Sqrt(Max(1.0f - (along - 1.0f) * (along - 1.0f), 0.0f));
    float taper = down < 0.5f ? FastPow((down + 1.0f) / 1.5f, 1.3f) : 0.0f;
    float width = Max(head, taper) * 0.92f;
    lower = Clamp(along - 1.0f, 0.0f, 1.0f);
    if (width <= 0.001f)
        return -1.0f;
    return 1.0f - Abs(across) / width;
}

ImageData MakeLensDropTexture()
{
    constexpr int FRAME = 64;
    Canvas canvas(FRAME * 4, FRAME, Color{0.27f, 0.27f, 0.27f, 0.0f});
    for (int frame = 0; frame < 2; frame++) {
        int length = frame == 0 ? FRAME : FRAME * 2;
        for (int y = 0; y < FRAME; y++) {
            for (int x = 0; x < length; x++) {
                float down = (x + 0.5f) / length * 2.0f - 1.0f;
                float across = (y + 0.5f) / FRAME * 2.0f - 1.0f;
                float lower = 0.0f;
                float inside = DropInside(frame == 1, down, across, lower);
                float coverage = Clamp(inside / 0.08f, 0.0f, 1.0f);
                float edge = Clamp(1.0f - inside / 0.2f, 0.0f, 1.0f) * coverage;
                // The scene shows through the whole drop; its lower edge darker, its upper edge a little lighter.
                float level = 0.3f - 0.11f * edge * lower + 0.05f * edge * (1.0f - lower);
                float alpha = coverage * (0.38f + 0.25f * edge * lower);
                canvas.At(frame * FRAME + x, y) = Color{level, level, level, alpha};
            }
        }
    }
    return canvas.ToImage();
}

ImageData MakeShadowTexture()
{
    constexpr int SIZE = 64;
    Canvas canvas(SIZE, SIZE, Color{0.1f, 0.08f, 0.06f, 0.0f});
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float px = (x + 0.5f) / SIZE * 2.0f - 1.0f;
            float py = (y + 0.5f) / SIZE * 2.0f - 1.0f;
            float r = Sqrt(px * px + py * py);
            canvas.At(x, y).a = 0.6f * SmoothStep(1.0f, 0.25f, r);
        }
    }
    return canvas.ToImage();
}

} // namespace content
