// Noise for procedural content: hashed value noise, fractal sums and cellular noise (docs/design.md §7).
#include "content/noise.h"

#include <math.h>

namespace content {

// --- Lattice hashing

static int Wrap(int v, int period)
{
    if (period <= 0)
        return v;
    // Nearly every lattice point is in the period or next to it: no division (a slow one on the console).
    if (v >= 0 && v < period)
        return v;
    if (v < 0 && v >= -period)
        return v + period;
    if (v >= period && v < 2 * period)
        return v - period;
    int r = v % period;
    return r < 0 ? r + period : r;
}

// The hash itself, inlined into the noise functions.
static inline float HashInline(int x, int y, uint32_t seed)
{
    uint32_t h = static_cast<uint32_t>(x) * 0x8DA6B343u ^ static_cast<uint32_t>(y) * 0xD8163841u ^ seed * 0xCB1AB31Fu;
    h ^= h >> 13;
    h *= 0x5BD1E995u;
    h ^= h >> 15;
    return (h >> 8) * (1.0f / 16777216.0f);
}

float Hash2(int x, int y, uint32_t seed)
{
    return HashInline(x, y, seed);
}

// --- Value noise and fractal sums

float SmoothStep(float e0, float e1, float x)
{
    float t = (x - e0) / (e1 - e0);
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    return t * t * (3.0f - 2.0f * t);
}

// floor() for the noise lattice without a library call (it is the hot path of every texture).
static inline int FastFloor(float v)
{
    int i = static_cast<int>(v);
    return v < static_cast<float>(i) ? i - 1 : i;
}

// The corner values of the lattice cell a seed's noise used last: a texture's next texel nearly always falls in the
// same cell, so its four hashes are not worked out again. A slot per seed (by its low bits), as a texel mixes many
// noises. The content is made on one thread at a time (the loading thread, or a host tool).
struct LatticeCell {
    int x = 0;
    int y = 0;
    int period = -1;
    uint32_t seed = 0;
    float corners[4] = {};
};

constexpr int LATTICE_SLOTS = 64;
static LatticeCell latticeCells[LATTICE_SLOTS];

float ValueNoise(float x, float y, uint32_t seed, int period)
{
    int ix = FastFloor(x);
    int iy = FastFloor(y);
    float tx = x - static_cast<float>(ix);
    float ty = y - static_cast<float>(iy);
    tx = tx * tx * tx * (tx * (tx * 6.0f - 15.0f) + 10.0f);
    ty = ty * ty * ty * (ty * (ty * 6.0f - 15.0f) + 10.0f);
    LatticeCell& cell = latticeCells[seed & (LATTICE_SLOTS - 1)];
    if (cell.x != ix || cell.y != iy || cell.period != period || cell.seed != seed) {
        int x0 = Wrap(ix, period);
        int y0 = Wrap(iy, period);
        int x1 = x0 + 1;
        int y1 = y0 + 1;
        if (period > 0) {
            x1 = x1 == period ? 0 : x1;
            y1 = y1 == period ? 0 : y1;
        }
        cell.x = ix;
        cell.y = iy;
        cell.period = period;
        cell.seed = seed;
        cell.corners[0] = HashInline(x0, y0, seed);
        cell.corners[1] = HashInline(x1, y0, seed);
        cell.corners[2] = HashInline(x0, y1, seed);
        cell.corners[3] = HashInline(x1, y1, seed);
    }
    float a = cell.corners[0];
    float b = cell.corners[1];
    float c = cell.corners[2];
    float d = cell.corners[3];
    float top = a + (b - a) * tx;
    float bottom = c + (d - c) * tx;
    return top + (bottom - top) * ty;
}

float Fbm(float x, float y, int octaves, uint32_t seed, int period, float gain)
{
    float sum = 0.0f;
    float amplitude = 1.0f;
    float total = 0.0f;
    for (int i = 0; i < octaves; i++) {
        sum += ValueNoise(x, y, seed + static_cast<uint32_t>(i) * 101u, period) * amplitude;
        total += amplitude;
        amplitude *= gain;
        x *= 2.0f;
        y *= 2.0f;
        if (period > 0)
            period *= 2;
    }
    return sum / total;
}

float RidgedFbm(float x, float y, int octaves, uint32_t seed, int period)
{
    float sum = 0.0f;
    float amplitude = 1.0f;
    float total = 0.0f;
    for (int i = 0; i < octaves; i++) {
        float n = 1.0f - Abs(ValueNoise(x, y, seed + static_cast<uint32_t>(i) * 131u, period) * 2.0f - 1.0f);
        sum += n * n * amplitude;
        total += amplitude;
        amplitude *= 0.5f;
        x *= 2.0f;
        y *= 2.0f;
        if (period > 0)
            period *= 2;
    }
    return sum / total;
}

// --- Cellular noise

// The feature points' hashes of the 3 x 3 cells around the cell a seed's cellular noise used last, kept like the
// lattice corners above (neighbouring texels search the same cells).
struct CellNeighbourhood {
    int x = 0;
    int y = 0;
    int period = -1;
    uint32_t seed = 0;
    int wrappedX[9] = {};
    int wrappedY[9] = {};
    float hashX[9] = {};
    float hashY[9] = {};
};

static CellNeighbourhood cellNeighbourhoods[LATTICE_SLOTS];

static const CellNeighbourhood& Neighbourhood(int ix, int iy, uint32_t seed, int period)
{
    CellNeighbourhood& n = cellNeighbourhoods[seed & (LATTICE_SLOTS - 1)];
    if (n.x == ix && n.y == iy && n.period == period && n.seed == seed)
        return n;
    n.x = ix;
    n.y = iy;
    n.period = period;
    n.seed = seed;
    for (int k = 0; k < 9; k++) {
        int hx = Wrap(ix + k % 3 - 1, period);
        int hy = Wrap(iy + k / 3 - 1, period);
        n.wrappedX[k] = hx;
        n.wrappedY[k] = hy;
        n.hashX[k] = HashInline(hx, hy, seed);
        n.hashY[k] = HashInline(hx, hy, seed + 77u);
    }
    return n;
}

void Cellular(float x, float y, uint32_t seed, int period, float& f1, float& f2)
{
    int ix = FastFloor(x);
    int iy = FastFloor(y);
    const CellNeighbourhood& cells = Neighbourhood(ix, iy, seed, period);
    // Squared distances while searching; one square root each at the end.
    float d1 = 81.0f;
    float d2 = 81.0f;
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int cx = ix + dx;
            int cy = iy + dy;
            int k = (dy + 1) * 3 + dx + 1;
            float px = cx + cells.hashX[k] - x;
            float py = cy + cells.hashY[k] - y;
            float d = px * px + py * py;
            if (d < d1) {
                d2 = d1;
                d1 = d;
            } else if (d < d2) {
                d2 = d;
            }
        }
    }
    f1 = Sqrt(d1);
    f2 = Sqrt(d2);
}

CellHit NearestCell(float x, float y, int period, uint32_t seed, float angular)
{
    CellHit hit;
    int ix = FastFloor(x);
    int iy = FastFloor(y);
    const CellNeighbourhood& cells = Neighbourhood(ix, iy, seed, period);
    for (int dy = -1; dy <= 1; dy++) {
        for (int dx = -1; dx <= 1; dx++) {
            int cx = ix + dx;
            int cy = iy + dy;
            int k = (dy + 1) * 3 + dx + 1;
            int hx = cells.wrappedX[k];
            int hy = cells.wrappedY[k];
            float px = cx + 0.05f + 0.9f * cells.hashX[k];
            float py = cy + 0.05f + 0.9f * cells.hashY[k];
            float ax = Abs(px - x);
            float ay = Abs(py - y);
            float round = Sqrt(ax * ax + ay * ay);
            float d = round + (Max(ax, ay) - round) * angular;
            if (d < hit.f1) {
                hit.f2 = hit.f1;
                hit.f1 = d;
                hit.cellX = hx;
                hit.cellY = hy;
                hit.pointX = px;
                hit.pointY = py;
            } else if (d < hit.f2) {
                hit.f2 = d;
            }
        }
    }
    return hit;
}

} // namespace content
