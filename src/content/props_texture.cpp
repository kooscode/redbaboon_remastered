// The props texture atlas (props_layout.h, 512 x 512): palm fronds, banana leaves, creepers and jungle crowns
// (cut-outs), bark, clay roof tiles, lime plaster and silvered board walls, the supply crate, planks, rock, canyon
// beds, masonry, a carved frieze and an ape idol's face, rusted riveted iron, corrugated iron, painted steel, banners,
// flags and solid swatches. Realistic and weathered (ART_DIRECTION.md). docs/design.md §7.
#include "content/content.h"
#include "content/emblems.h"
#include "content/noise.h"
#include "content/paint.h"
#include "content/props_layout.h"

#include <math.h>

namespace content {

// Calls paint(local x 0..1, local y 0..1, existing colour) for every pixel of an atlas rectangle.
template <typename F>
static void FillRect(Canvas& canvas, const AtlasRect& r, F paint)
{
    for (int y = 0; y < r.h; y++) {
        for (int x = 0; x < r.w; x++) {
            Vec2 p = {(x + 0.5f) / r.w, (y + 0.5f) / r.h};
            canvas.At(r.x + x, r.y + y) = paint(p, canvas.At(r.x + x, r.y + y));
        }
    }
}

// Transparent texel of a cut-out, with a colour close to the shape's so filtering does not fringe.
static Color Clear(uint32_t rgb)
{
    return Hex(rgb, 0.0f);
}

// Fine grain so flat areas dither instead of banding in 16-bit colour.
static float Grain(Vec2 p, float scale, uint32_t seed)
{
    return Hash2(static_cast<int>(p.x * scale), static_cast<int>(p.y * scale), seed) - 0.5f;
}

// Shades a height field h(p) lit from the top-left (as relief carved into a surface): returns a brightness
// multiplier around 1 and writes the cavity term (how far the point sits below its surroundings).
template <typename H>
static float Relief(H h, Vec2 p, float texel, float strength, float& cavity)
{
    float c = h(p);
    float l = h(Vec2{p.x - texel, p.y});
    float r = h(Vec2{p.x + texel, p.y});
    float u = h(Vec2{p.x, p.y - texel});
    float d = h(Vec2{p.x, p.y + texel});
    cavity = (l + r + u + d) * 0.25f - c;
    // Light from the top-left: surfaces rising toward it are lit.
    float slope = (l - r) * 0.6f + (u - d) * 0.8f;
    return 1.0f - strength * slope;
}

// --- Vegetation

// One palm frond from above (base at the bottom): a pale rachis up the middle and pinnate leaflets slanting toward
// the tip, gaps between them, some leaflets dry and brown, tips browning.
static Color FrondTexel(Vec2 p, Color)
{
    float t = 1.0f - p.y;
    float dx = Abs(p.x - 0.5f);
    float half = 0.48f * FastPow(Max(FastSin(Min(t * 1.08f, 1.0f) * PI), 0.0f), 0.55f) * (t < 0.08f ? t / 0.08f : 1.0f);
    if (dx > half + 0.01f)
        return Clear(0x2E4A22);
    if (dx < 0.03f * (1.0f - t * 0.7f))
        return Shade(Hex(0x8A8456), 0.85f + 0.3f * t);
    float s = t * 34.0f - dx * 22.0f;
    float index = Floor(s);
    float within = s - index;
    float taper = 1.0f - dx / Max(half, 0.01f);
    if (Abs(within - 0.45f) > 0.32f * (0.35f + 0.65f * taper))
        return Clear(0x2E4A22);
    float side = p.x < 0.5f ? 0.0f : 1.0f;
    float id = Hash2(static_cast<int>(index), static_cast<int>(side), 701u);
    Color c = Mix(Hex(0x24401C), Hex(0x4A6A2C), 0.3f + 0.5f * id + 0.2f * (within - 0.45f));
    // The leaflet's midrib, lighter.
    if (Abs(within - 0.45f) < 0.05f)
        c = Shade(c, 1.15f);
    c = Mix(c, Hex(0x7A6A3A), SmoothStep(0.55f, 0.95f, 1.0f - taper) * 0.5f);
    if (id > 0.9f)
        c = Mix(c, Hex(0x7A5E36), 0.8f);
    c = Shade(c, 1.0f + 0.08f * Grain(p, 64.0f, 703u));
    c.a = 1.0f;
    return c;
}

// Banana plant leaf: a broad blade with a pale midrib, side veins, wind tears and dry brown edges.
static Color BananaLeafTexel(Vec2 p, Color)
{
    float t = 1.0f - p.y;
    float half = 0.44f * Sqrt(Max(FastSin(Min(t * 1.05f, 1.0f) * PI), 0.0f));
    float dx = Abs(p.x - 0.5f);
    float k = t * 9.0f;
    bool tear = Abs(k - Floor(k) - 0.5f) < 0.05f && (static_cast<int>(k) % 3 == 1) && dx > 0.06f;
    if (dx > half || tear)
        return Clear(0x3A5A26);
    float n = Fbm(p.x * 10.0f, p.y * 10.0f, 2, 503u);
    Color c = Mix(Hex(0x2E5222), Hex(0x4E7032), Clamp(dx / 0.44f + 0.2f * n, 0.0f, 1.0f));
    float vein = Abs(((p.y + dx * 0.6f) * 26.0f) - Floor((p.y + dx * 0.6f) * 26.0f) - 0.5f);
    if (vein < 0.08f)
        c = Shade(c, 0.86f);
    c = Mix(c, Hex(0x6E5A34), SmoothStep(half - 0.06f, half, dx) * 0.7f);
    if (dx < 0.025f)
        c = Hex(0x9AA070);
    c.a = 1.0f;
    return c;
}

static Color TrunkTexel(Vec2 p, Color)
{
    float ring = p.y * 18.0f - Floor(p.y * 18.0f);
    float n = Fbm(p.x * 8.0f, p.y * 40.0f, 3, 507u, 8);
    Color c = Mix(Hex(0x5A5244), Hex(0x8A7E68), n);
    if (ring < 0.16f)
        c = Shade(c, 0.55f + ring * 2.5f);
    float fibre = ValueNoise(p.x * 32.0f, p.y * 4.0f, 509u, 32);
    c = Shade(c, 0.9f + 0.2f * fibre);
    return c;
}

// Hanging creepers: a dozen strands of different lengths with small leaves along them.
static Color VinesTexel(Vec2 p, Color)
{
    constexpr int STRANDS = 9;
    float best = 1e9f;
    float leafHit = 0.0f;
    for (int i = 0; i < STRANDS; i++) {
        float x0 = (i + 0.5f) / STRANDS + 0.04f * (Hash2(i, 0, 711u) - 0.5f);
        float length = 0.45f + 0.55f * Hash2(i, 1, 711u);
        if (p.y > length)
            continue;
        float x = x0 + 0.025f * FastSin(p.y * 9.0f + i * 1.7f);
        float d = Abs(p.x - x) - 0.006f;
        best = Min(best, d);
        // Leaves alternate along the strand.
        float k = p.y * 26.0f + i * 0.37f;
        float within = k - Floor(k);
        float side = (static_cast<int>(Floor(k)) % 2 == 0) ? 1.0f : -1.0f;
        float lx = p.x - (x + side * 0.03f);
        float ly = (within - 0.5f) / 26.0f;
        float leaf = (lx * lx) / (0.03f * 0.03f) + (ly * ly) / (0.012f * 0.012f);
        if (leaf < 1.0f)
            leafHit = 1.0f - leaf;
    }
    if (leafHit > 0.0f) {
        Color c = Mix(Hex(0x22401C), Hex(0x4A6A30), leafHit);
        c.a = 1.0f;
        return c;
    }
    if (best < 0.0f)
        return Hex(0x3A3A22);
    return Clear(0x2A3E1E);
}

// A broadleaf crown as a lumpy dome of leaf clusters, from a seed; returns alpha 0 outside. lit: light from above.
static Color CrownTexel(Vec2 q, float aspect, uint32_t seed, bool fromAbove)
{
    // Leaf clusters: cellular cells, each a little dome.
    float f1 = 0.0f;
    float f2 = 0.0f;
    Cellular(q.x * 9.0f * aspect, q.y * 9.0f, seed, 0, f1, f2);
    float cluster = SmoothStep(0.75f, 0.1f, f1);
    float l1 = 0.0f;
    float l2 = 0.0f;
    Cellular(q.x * 36.0f * aspect, q.y * 36.0f, seed + 5u, 0, l1, l2);
    float leaf = SmoothStep(0.0f, 0.18f, l2 - l1);
    // The crown's outline: a dome (side view) or a disc (from above), roughened by the clusters.
    float r;
    if (fromAbove) {
        r = Sqrt((q.x - 0.5f) * (q.x - 0.5f) + (q.y - 0.5f) * (q.y - 0.5f)) / 0.48f;
    } else {
        float dx = (q.x - 0.5f) / 0.48f;
        float dy = (q.y - 0.62f) / (q.y < 0.62f ? 0.58f : 0.36f);
        r = Sqrt(dx * dx + dy * dy);
    }
    float edge = r - 0.18f * cluster - 0.08f * leaf;
    if (edge > 0.82f)
        return Clear(0x24401C);
    float up = fromAbove ? 1.0f - r * 0.6f : 1.0f - q.y;
    float light = 0.35f + 0.45f * cluster * leaf + 0.35f * up - 0.25f * SmoothStep(0.5f, 0.85f, edge) * 0.0f;
    Color c = Mix(Hex(0x14260F), Hex(0x3C5E26), Clamp(light, 0.0f, 1.0f));
    float hue = ValueNoise(q.x * 4.0f, q.y * 4.0f, seed + 9u);
    c = Mix(c, Shade(Hex(0x4A5A24), Clamp(light, 0.3f, 1.0f)), SmoothStep(0.6f, 0.9f, hue) * 0.5f);
    c.a = 1.0f;
    return c;
}

static Color CanopyTexel(Vec2 p, Color)
{
    return CrownTexel(p, 2.0f, 721u, false);
}

static Color CanopyTopTexel(Vec2 p, Color)
{
    return CrownTexel(p, 1.0f, 731u, true);
}

// --- Buildings

// Clay roof tiles, light so the vertex colour gives the clay (faded terracotta, grey, sooty): barrel rows, broken
// and slipped tiles, lichen and grime streaks.
static Color RoofTexel(Vec2 p, Color)
{
    float rows = p.y * 8.0f;
    int row = static_cast<int>(rows);
    float fy = rows - row;
    float cols = p.x * 16.0f + (row % 2) * 0.5f;
    int col = static_cast<int>(cols);
    float fx = cols - col;
    float var = Hash2(col, row, 509u);
    Color c = Shade(Hex(0xE8E0D4), 0.8f + 0.2f * var);
    c = Shade(c, 0.78f + 0.3f * FastSin(fx * PI));
    if (fy > 0.82f)
        c = Shade(c, 0.55f);
    float lichen = SmoothStep(0.62f, 0.75f, Fbm(p.x * 6.0f, p.y * 6.0f, 3, 511u, 6));
    c = Mix(c, Hex(0x8A8A6A), lichen * 0.6f);
    float grime = ValueNoise(p.x * 24.0f, p.y * 2.0f, 513u, 2);
    c = Shade(c, 0.85f + 0.2f * grime);
    if (var > 0.94f)
        c = Shade(c, 0.45f);
    return c;
}

// Opening in a wall (door on the left half, window on the right) in wall pixel units (96 x 64): returns true and
// the opening's colour when inside one.
static bool WallOpening(Vec2 p, Color& c)
{
    float px = p.x * 96.0f;
    float py = p.y * 64.0f;
    if (px > 12.0f && px < 34.0f && py > 20.0f) {
        c = Hex(0x4A3424);
        if (px < 14.0f || px > 32.0f || py < 22.0f)
            c = Hex(0x2A1C12);
        float plank = Abs((px - 12.0f) / 5.5f - Floor((px - 12.0f) / 5.5f) - 0.5f);
        if (plank > 0.44f)
            c = Shade(c, 0.7f);
        c = Shade(c, 0.85f + 0.3f * ValueNoise(px * 0.5f, py * 0.1f, 515u));
        return true;
    }
    for (int w = 0; w < 2; w++) {
        float wx = 52.0f + w * 24.0f;
        if (px > wx - 8.0f && px < wx + 8.0f && py > 16.0f && py < 38.0f) {
            c = Hex(0x14181A);
            if (Abs(px - wx) < 0.8f || Abs(py - 27.0f) < 0.8f)
                c = Hex(0x5A4A3A);
            return true;
        }
        bool shutter = (px > wx - 13.0f && px < wx - 8.0f) || (px > wx + 8.0f && px < wx + 13.0f);
        if (shutter && py > 16.0f && py < 38.0f) {
            c = (static_cast<int>(py) % 3) == 0 ? Hex(0x3A3A30) : Hex(0x5A5A48);
            return true;
        }
    }
    return false;
}

// Lime plaster, light so the vertex colour tints it: stained, patches fallen off showing stone, damp rising from the
// ground, rain streaks under the eaves.
static Color WallTexel(Vec2 p, Color)
{
    Color c;
    if (WallOpening(p, c))
        return c;
    float n = Fbm(p.x * 12.0f, p.y * 8.0f, 3, 511u);
    c = Shade(Hex(0xE0D8C8), 0.85f + 0.15f * n);
    float spall = SmoothStep(0.66f, 0.7f, Fbm(p.x * 5.0f + 2.0f, p.y * 5.0f, 3, 517u));
    Color stone = Shade(Hex(0x8A8070), 0.8f + 0.3f * ValueNoise(p.x * 30.0f, p.y * 20.0f, 519u));
    c = Mix(c, stone, spall);
    c = Mix(c, Hex(0x6A6250), SmoothStep(0.7f, 1.0f, p.y) * 0.55f);
    float streak = ValueNoise(p.x * 40.0f, p.y * 1.5f, 521u);
    c = Shade(c, 1.0f - 0.25f * streak * SmoothStep(0.4f, 0.0f, p.y));
    return c;
}

// Silvered vertical boards with battens, nail rust, a door (left half) and a shuttered window (right half).
static Color TimberTexel(Vec2 p, Color)
{
    Color c;
    if (WallOpening(p, c))
        return Shade(c, 0.85f);
    float boards = p.x * 12.0f;
    int board = static_cast<int>(boards);
    float fx = boards - board;
    float id = Hash2(board, 0, 523u);
    float grain = ValueNoise(p.x * 64.0f, p.y * 6.0f + id * 9.0f, 525u);
    c = Mix(Hex(0x6A6258), Hex(0x9A9284), 0.4f * id + 0.6f * grain);
    if (fx < 0.06f || fx > 0.94f)
        c = Shade(c, 0.45f);
    // Weathering: darker at the foot, water stains under the eaves, rusty nail runs.
    c = Shade(c, 1.0f - 0.35f * SmoothStep(0.75f, 1.0f, p.y));
    float nail = (Abs(fx - 0.5f) < 0.06f && Abs(p.y * 4.0f - Floor(p.y * 4.0f + 0.5f)) < 0.03f) ? 1.0f : 0.0f;
    c = Mix(c, Hex(0x5A3420), nail);
    c = Mix(c, Hex(0x6A4A30), SmoothStep(0.8f, 0.95f, ValueNoise(p.x * 48.0f, p.y * 3.0f, 527u)) * 0.4f);
    return c;
}

// Rusty corrugated iron: ribs along v, galvanised grey worn to rust in patches, streaks running down, nail lines.
static Color CorrugatedTexel(Vec2 p, Color)
{
    float rib = FastSin(p.x * 16.0f * PI);
    float rust = SmoothStep(0.4f, 0.7f, Fbm(p.x * 4.0f, p.y * 3.0f, 4, 531u, 4));
    float streak = ValueNoise(p.x * 48.0f, p.y * 2.0f, 533u, 2);
    Color metal = Mix(Hex(0x7A7C78), Hex(0x9A9890), streak);
    Color rusty = Mix(Hex(0x6A3218), Hex(0x9A5428), ValueNoise(p.x * 32.0f, p.y * 32.0f, 535u, 32));
    Color c = Mix(metal, rusty, Clamp(rust + 0.5f * streak * rust, 0.0f, 1.0f));
    c = Shade(c, 0.8f + 0.28f * rib);
    if (Abs(p.y - 0.06f) < 0.012f || Abs(p.y - 0.94f) < 0.012f)
        c = Shade(c, 0.6f);
    return c;
}

// Rivets along a seam: dark ring, lit dome, a rust bleed below.
static Color Rivets(Color c, float along, float across, float spacing)
{
    float k = along / spacing;
    float d = Sqrt((k - Floor(k) - 0.5f) * (k - Floor(k) - 0.5f) * spacing * spacing + across * across);
    if (d < 0.012f)
        return Mix(Hex(0x2A221C), Hex(0x8A6A50), SmoothStep(0.012f, 0.0f, d));
    return c;
}

// Riveted iron plates, blackened and rusting: two staggered rows of plates per tile, lapped seams with rivet lines,
// rust bleeding down from every seam and rivet, scabs of flaking rust.
static Color IronTexel(Vec2 p, Color)
{
    float rowF = p.y * 2.0f;
    int row = static_cast<int>(rowF);
    float fy = rowF - row;
    float colF = p.x * 2.0f + (row % 2) * 0.5f;
    int col = static_cast<int>(colF);
    float fx = colF - col;
    float id = Hash2(col % 2, row, 541u);
    Color c = Mix(Hex(0x2E2C2A), Hex(0x4A4440), id);
    float n = Fbm(p.x * 8.0f, p.y * 8.0f, 4, 543u, 8);
    c = Shade(c, 0.85f + 0.3f * n);
    // Rust: bleeding down from the top seam of each plate, and scabs.
    float bleed = SmoothStep(0.5f, 0.0f, fy) * ValueNoise(p.x * 40.0f, p.y * 2.0f, 545u, 2);
    float scab = SmoothStep(0.62f, 0.72f, Fbm(p.x * 6.0f + 3.0f, p.y * 6.0f, 3, 547u, 6));
    Color rust = Mix(Hex(0x5A2A14), Hex(0x8A4A22), ValueNoise(p.x * 64.0f, p.y * 64.0f, 549u, 64));
    c = Mix(c, rust, Clamp(bleed * 0.8f + scab, 0.0f, 1.0f));
    // Lapped seams: shadow under the edge, highlight on it.
    if (fy < 0.03f)
        c = Shade(c, 0.4f);
    else if (fy < 0.05f)
        c = Shade(c, 1.4f);
    if (fx < 0.02f)
        c = Shade(c, 0.5f);
    c = Rivets(c, p.x, (fy - 0.09f) * 0.5f, 1.0f / 24.0f);
    c = Rivets(c, p.y, (fx - 0.05f) * 0.5f, 1.0f / 16.0f);
    return c;
}

// Pale painted steel (tinted by the vertex colour: hulls, tanks, cranes): chipped to rust, streaks from the top,
// weld seams.
static Color PaintedTexel(Vec2 p, Color)
{
    float n = Fbm(p.x * 6.0f, p.y * 6.0f, 3, 551u, 6);
    Color c = Shade(Hex(0xD8D4CC), 0.88f + 0.16f * n);
    float streak = ValueNoise(p.x * 36.0f, p.y * 1.0f + 0.3f, 553u, 1) * SmoothStep(0.9f, 0.1f, p.y);
    c = Mix(c, Hex(0x7A4A2A), streak * 0.45f);
    float chip = SmoothStep(0.7f, 0.75f, Fbm(p.x * 10.0f, p.y * 10.0f, 3, 555u, 10));
    c = Mix(c, Hex(0x5A3420), chip);
    if (Abs(p.y - 0.5f) < 0.01f || Abs(p.x - 0.25f) < 0.008f)
        c = Shade(c, 0.7f);
    return c;
}

// --- Stone

// Coursed masonry: four courses of blocks of uneven width, dark joints, each block its own tone with chipped
// edges, moss in the joints and on the block tops, lichen spots.
static float MasonryHeight(Vec2 p, float& block, float& joint)
{
    float rows = p.y * 4.0f;
    int row = static_cast<int>(Floor(rows));
    float fy = rows - row;
    // Block edges along the row at hashed positions: 3 blocks per row per tile.
    float shift = Hash2(row & 3, 0, 561u);
    float colF = p.x * 3.0f + shift;
    int col = static_cast<int>(Floor(colF));
    float fx = colF - col;
    block = Hash2(((col % 3) + 3) % 3, row & 3, 563u);
    float edgeNoise = 0.04f * ValueNoise(p.x * 40.0f, p.y * 40.0f, 565u, 40);
    float ex = Min(fx, 1.0f - fx) / 3.0f * 4.0f;
    float ey = Min(fy, 1.0f - fy);
    float e = Min(ex, ey) - edgeNoise;
    joint = SmoothStep(0.05f, 0.0f, e);
    float face = SmoothStep(0.0f, 0.08f, e);
    return face * (0.9f + 0.1f * block) + 0.05f * Fbm(p.x * 16.0f, p.y * 16.0f, 2, 567u, 16);
}

static Color StoneTexel(Vec2 p, Color)
{
    float block = 0.0f;
    float joint = 0.0f;
    float cavity = 0.0f;
    float shade = Relief(
        [&](Vec2 q) {
            float b = 0.0f;
            float j = 0.0f;
            return MasonryHeight(q, b, j);
        },
        p, 1.0f / 128.0f, 6.0f, cavity);
    MasonryHeight(p, block, joint);
    Color c = Mix(Hex(0x6E6A5E), Hex(0x9A9482), block);
    c = Shade(c, Clamp(shade, 0.6f, 1.3f) * (0.88f + 0.2f * Fbm(p.x * 12.0f, p.y * 12.0f, 3, 569u, 12)));
    c = Mix(c, Hex(0x1E1C16), joint * 0.75f);
    float moss = SmoothStep(0.45f, 0.7f, Fbm(p.x * 4.0f, p.y * 4.0f, 3, 571u, 4));
    c = Mix(c, Hex(0x34452A), Clamp(joint * moss * 1.2f + moss * 0.35f, 0.0f, 0.85f));
    float lichen = SmoothStep(0.8f, 0.86f, ValueNoise(p.x * 24.0f, p.y * 24.0f, 573u, 24));
    c = Mix(c, Hex(0xA8A68A), lichen * 0.5f);
    return c;
}

// Carved frieze: a band of angular glyph panels (stepped frets and squares) cut into the stone, between plain
// mouldings; worn, cracked and mossy. Wraps in u (four panels per tile).
static float FriezeHeight(Vec2 p)
{
    // Mouldings top and bottom.
    if (p.y < 0.12f || p.y > 0.88f)
        return (p.y < 0.06f || p.y > 0.94f) ? 0.6f : 1.0f;
    float panelF = p.x * 4.0f;
    int panel = static_cast<int>(Floor(panelF));
    float fx = panelF - panel;
    float fy = (p.y - 0.12f) / 0.76f;
    if (fx < 0.06f || fx > 0.94f || fy < 0.04f || fy > 0.96f)
        return 1.0f;
    // A 5 x 5 glyph grid per panel, each glyph cell raised or cut from a hash (mirrored left-right: carved symbols).
    int gx = static_cast<int>((fx - 0.06f) / 0.88f * 5.0f);
    int gy = static_cast<int>((fy - 0.04f) / 0.92f * 5.0f);
    int mx = gx < 2 ? gx : 4 - gx;
    float on = Hash2(mx + (panel % 4) * 7, gy, 581u);
    // The outer ring of the glyph is always cut, a step fret inside.
    bool ring = gx == 0 || gx == 4 || gy == 0 || gy == 4;
    return ring ? 0.75f : (on > 0.45f ? 1.0f : 0.35f);
}

static Color CarvedTexel(Vec2 p, Color)
{
    float cavity = 0.0f;
    float shade = Relief(FriezeHeight, p, 1.0f / 128.0f, 2.5f, cavity);
    float wear = Fbm(p.x * 8.0f, p.y * 8.0f, 4, 583u, 8);
    Color c = Mix(Hex(0x6A665A), Hex(0x948E7C), wear);
    c = Shade(c, Clamp(shade, 0.45f, 1.35f) * (1.0f - Clamp(cavity * 3.0f, 0.0f, 0.4f)));
    float moss = SmoothStep(0.5f, 0.72f, Fbm(p.x * 5.0f, p.y * 5.0f + 3.0f, 3, 585u, 5));
    c = Mix(c, Hex(0x2E4024), moss * (0.4f + Clamp(cavity * 4.0f, 0.0f, 0.5f)));
    float crack = SmoothStep(0.975f, 0.995f, 1.0f - Abs(ValueNoise(p.x * 6.0f, p.y * 6.0f, 587u, 6) * 2.0f - 1.0f));
    c = Shade(c, 1.0f - 0.6f * crack);
    return c;
}

// The face of an ape idol carved in relief: a heavy brow ridge drawn down into a scowl, deep eye sockets, a broad
// flat nose, a jutting muzzle with the lips drawn back over long fangs. Height field, lit from above.
static float IdolFaceHeight(Vec2 p)
{
    float x = (p.x - 0.5f) * 2.0f;
    float y = (p.y - 0.5f) * 2.0f;
    float ax = Abs(x);
    // The head's mass.
    float h = SmoothStep(1.05f, 0.6f, Sqrt(x * x * 0.8f + y * y * 0.7f)) * 0.5f;
    // Brow ridge: a thick bar sloping down toward the middle (scowl).
    float browY = -0.38f + 0.1f * (1.0f - ax);
    h += 0.45f * SmoothStep(0.13f, 0.0f, Abs(y - browY)) * SmoothStep(0.95f, 0.7f, ax);
    // Eye sockets under the brow.
    float ex = ax - 0.36f;
    float ey = y + 0.18f;
    float socket = (ex * ex) / (0.17f * 0.17f) + (ey * ey) / (0.1f * 0.1f);
    h -= 0.4f * SmoothStep(1.2f, 0.2f, socket);
    // The eyes themselves, small and hard, deep in the sockets.
    h += 0.12f * SmoothStep(0.25f, 0.0f, (ex * ex + ey * ey) / (0.045f * 0.045f) * 0.1f);
    // Nose: broad and flat, with flared nostrils.
    float nose = SmoothStep(0.22f, 0.05f, ax) * SmoothStep(-0.2f, -0.05f, y) * SmoothStep(0.25f, 0.12f, y);
    h += 0.18f * nose;
    float nostril = ((ax - 0.12f) * (ax - 0.12f)) / (0.06f * 0.06f) + ((y - 0.16f) * (y - 0.16f)) / (0.04f * 0.04f);
    h -= 0.25f * SmoothStep(1.0f, 0.0f, nostril);
    // Muzzle: a jutting mass, the mouth a dark gash with fangs.
    float muzzle = (x * x) / (0.55f * 0.55f) + ((y - 0.45f) * (y - 0.45f)) / (0.32f * 0.32f);
    h += 0.35f * SmoothStep(1.0f, 0.3f, muzzle);
    float mouth = Abs(y - 0.5f - 0.08f * ax * ax) < 0.05f && ax < 0.42f ? 1.0f : 0.0f;
    h -= 0.45f * mouth;
    for (int side = -1; side <= 1; side += 2) {
        float fx = x - side * 0.24f;
        float fang = Abs(fx) < 0.05f * (1.0f - (y - 0.42f) / 0.24f) && y > 0.42f && y < 0.66f ? 1.0f : 0.0f;
        h = Max(h, fang * 0.85f);
    }
    // Weathering.
    h += 0.06f * (Fbm(p.x * 10.0f, p.y * 10.0f, 3, 591u) - 0.5f);
    return h;
}

static Color IdolFaceTexel(Vec2 p, Color)
{
    float cavity = 0.0f;
    float shade = Relief(IdolFaceHeight, p, 1.5f / 128.0f, 3.0f, cavity);
    float n = Fbm(p.x * 6.0f, p.y * 6.0f, 4, 593u);
    Color c = Mix(Hex(0x5E5A4E), Hex(0x8A8472), n);
    c = Shade(c, Clamp(shade, 0.4f, 1.4f) * (1.0f - Clamp(cavity * 6.0f, 0.0f, 0.65f)));
    // Moss and dark rain streaks running down from the brow.
    float moss = SmoothStep(0.55f, 0.75f, Fbm(p.x * 5.0f + 1.0f, p.y * 5.0f, 3, 595u));
    c = Mix(c, Hex(0x2C3C22), moss * 0.6f);
    float streak = ValueNoise(p.x * 30.0f, p.y * 1.5f, 597u) * SmoothStep(0.2f, 0.9f, p.y);
    c = Shade(c, 1.0f - 0.3f * streak);
    return c;
}

// Canyon beds for one 96 m slab (one tile, wraps in u and v): thirteen beds of sandstone, shale and limestone, 3-13 m
// thick, wavering; hard beds stand out pale with a lit lip and an overhang shadow below; shales finely laminated;
// vertical joints; dark varnish streaks running down from the ledges.
static Color StrataTexel(Vec2 p, Color)
{
    static const float THICK[13] = {9.0f, 4.0f, 13.0f, 5.0f, 7.0f, 11.0f, 6.0f, 3.5f, 8.0f, 4.5f, 12.0f, 5.0f, 8.0f};
    static const uint32_t BEDS[13] = {0x8A6E52, 0x6E5A4A, 0x9A8466, 0x76604E, 0x928A7A, 0x7E6450, 0xA08C70,
                                      0x6A5A4C, 0x8E7458, 0x72604E, 0x968466, 0x745E4C, 0x8A7860};
    static const bool HARD[13] = {true, false, true, false, true, false, true, false, true, false, true, false, true};
    float wobble = 1.6f * (ValueNoise(p.x * 3.0f, p.y * 2.0f, 541u, 3) - 0.5f) + 0.6f * FastSin(p.x * 2.0f * PI);
    float y = (1.0f - p.y) * 96.0f + wobble;
    y -= 96.0f * Floor(y / 96.0f);
    int bed = 0;
    float bottom = 0.0f;
    while (bed < 12 && y > bottom + THICK[bed]) {
        bottom += THICK[bed];
        bed++;
    }
    float depth = y - bottom;
    float fromTop = THICK[bed] - depth;
    Color c = Hex(BEDS[bed]);
    float n = Fbm(p.x * 8.0f, p.y * 16.0f, 3, 543u, 8);
    if (HARD[bed]) {
        // Blocky sandstone or limestone: a lit lip at the top, cross-bedding lines.
        c = Shade(c, 0.88f + 0.2f * n);
        if (fromTop < 0.6f)
            c = Shade(c, 1.12f);
        float cross = Abs(FastSin((p.x * 6.0f + depth * 0.4f) * PI));
        c = Shade(c, 0.94f + 0.06f * cross);
    } else {
        // Shale: fine laminations, recessed and shaded under the ledge above.
        float lam = FastSin(depth * 9.0f + n * 3.0f);
        c = Shade(c, 0.86f + 0.08f * lam + 0.12f * n);
        c = Shade(c, 0.7f + 0.3f * SmoothStep(0.0f, 2.0f, fromTop));
    }
    // Vertical joints in the hard beds (hashed per bed), dark.
    float jointsF = p.x * 5.0f + Hash2(bed, 0, 545u) * 5.0f;
    float jx = jointsF - Floor(jointsF);
    if (HARD[bed] && Abs(jx - 0.5f) < 0.012f + 0.01f * n)
        c = Shade(c, 0.5f);
    // Patches where the rock is stained darker or redder, across the beds.
    float patch = Fbm(p.x * 3.0f, p.y * 3.0f, 3, 551u, 3);
    c = Mix(c, Shade(c, 0.75f), SmoothStep(0.5f, 0.75f, patch));
    c = Mix(c, Hex(0x8A5A3E), SmoothStep(0.6f, 0.8f, 1.0f - patch) * 0.35f);
    // Varnish streaks down the face, scattered.
    float streak = ValueNoise(p.x * 40.0f, p.y * 2.0f, 547u, 40);
    c = Shade(c, 1.0f - 0.3f * SmoothStep(0.6f, 0.9f, streak));
    float grit = ValueNoise(p.x * 64.0f, p.y * 128.0f, 549u, 64);
    c = Shade(c, 0.93f + 0.14f * grit);
    c.a = 1.0f;
    return c;
}

// --- Materials

static Color PlanksTexel(Vec2 p, Color)
{
    float rows = p.y * 6.0f;
    int row = static_cast<int>(rows);
    float fy = rows - row;
    float grain = Fbm(p.x * 3.0f + row * 7.0f, fy * 2.0f + row, 3, 513u, 3);
    Color c = Mix(Hex(0x5E5446), Hex(0x8A7E6A), grain);
    c = Shade(c, 0.85f + 0.2f * Hash2(row, 0, 515u));
    float stain = SmoothStep(0.55f, 0.8f, Fbm(p.x * 4.0f, p.y * 4.0f, 2, 517u, 4));
    c = Mix(c, Hex(0x3A3428), stain * 0.4f);
    if (fy < 0.08f)
        c = Shade(c, 0.45f);
    return c;
}

static Color RockTexel(Vec2 p, Color)
{
    float n = Fbm(p.x * 6.0f, p.y * 6.0f, 4, 517u, 6);
    float f1 = 0.0f;
    float f2 = 0.0f;
    Cellular(p.x * 5.0f, p.y * 5.0f, 519u, 5, f1, f2);
    Color c = Mix(Hex(0x5A544C), Hex(0x948A7C), n);
    if (f2 - f1 < 0.05f)
        c = Shade(c, 0.55f);
    float lichen = SmoothStep(0.8f, 0.86f, ValueNoise(p.x * 16.0f, p.y * 16.0f, 521u, 16));
    c = Mix(c, Hex(0x8A8A70), lichen * 0.4f);
    return c;
}

// The supply crate: a nailed board box with a darker frame and a stencilled mark (no emblem).
static Color CrateTexel(Vec2 p, Color)
{
    float aa = 1.0f / 64.0f;
    Color c = PlanksTexel(Vec2{p.x, p.y * 0.66f}, Color{});
    c = Shade(Mix(c, Hex(0x8A7050), 0.4f), 1.05f);
    float frame = Min(Min(p.x, 1.0f - p.x), Min(p.y, 1.0f - p.y));
    if (frame < 0.1f)
        c = Shade(Hex(0x5A4430), 0.9f + frame);
    // Stencil: a broad bar across the middle and the lot number, worn.
    float wear = SmoothStep(0.3f, 0.6f, ValueNoise(p.x * 20.0f, p.y * 20.0f, 523u));
    float text = SdText(Vec2{(p.x - 0.2f) * 26.0f, (p.y - 0.4f) * 26.0f}, "A7", 1.5f) - 0.45f;
    float ink = Max(Coverage(text, aa * 26.0f), Coverage(Abs(p.y - 0.72f) - 0.035f, aa));
    c = Mix(c, Hex(0x1E1A14), ink * wear * 0.85f);
    return c;
}

static Color FlagTexel(Vec2 p, Color)
{
    float aa = 1.0f / 64.0f;
    // Frayed fly end (right edge) and holes as a cut-out.
    float fray = 0.88f + 0.1f * FastSin(p.y * 40.0f) * FastSin(p.y * 13.0f);
    if (p.x > fray || SmoothStep(0.8f, 0.84f, ValueNoise(p.x * 9.0f, p.y * 9.0f, 525u)) > 0.5f)
        return Clear(0x1A1A1A);
    Color c = Shade(Hex(0x1C1A18), 0.85f + 0.25f * Fbm(p.x * 6.0f, p.y * 6.0f, 2, 521u));
    Vec2 q = {(p.x - 0.47f) * 2.4f, (p.y - 0.5f) * 2.4f};
    c = PaintPirateInsignia(c, q, aa * 2.4f, Hex(0xC8C0AA));
    c = Shade(c, 0.85f + 0.2f * ValueNoise(p.x * 16.0f, p.y * 16.0f, 527u));
    c.a = 1.0f;
    return c;
}

// The harbour's ensign: faded oxblood and khaki bands with a bone disc and a dark anchor-like cross.
static Color TownFlagTexel(Vec2 p, Color)
{
    float aa = 1.0f / 32.0f;
    Color c = p.y < 0.33f || p.y > 0.67f ? Hex(0x6A1E1A) : Hex(0xB0A07A);
    Vec2 q = {(p.x - 0.3f) * 4.0f, (p.y - 0.5f) * 2.0f};
    float d = Sqrt(q.x * q.x + q.y * q.y);
    c = Over(c, Hex(0xD8CCB0), Coverage(d - 0.62f, aa * 4.0f));
    float cross = Min(SdBox(q, Vec2{0.0f, 0.0f}, Vec2{0.08f, 0.45f}), SdBox(q, Vec2{0.0f, -0.18f}, Vec2{0.3f, 0.07f}));
    c = Over(c, Hex(0x2A2420), Coverage(cross, aa * 4.0f));
    c = Shade(c, 0.85f + 0.2f * Fbm(p.x * 6.0f, p.y * 3.0f, 2, 529u));
    c.a = 1.0f;
    return c;
}

// An ape-made war banner: coarse dark cloth on a pole sleeve, a crude bone-white ape skull daubed with a brush,
// red handprints, a ragged, holed lower edge (cut-out).
static Color BannerTexel(Vec2 p, Color)
{
    float aa = 1.0f / 64.0f;
    float ragged = 0.86f + 0.1f * FastSin(p.x * 23.0f) * FastSin(p.x * 7.0f + 1.0f) - 0.12f * Abs(p.x - 0.5f);
    float hole = SmoothStep(0.8f, 0.83f, ValueNoise(p.x * 7.0f, p.y * 9.0f, 601u));
    if (p.y > ragged || (hole > 0.5f && p.y > 0.15f))
        return Clear(0x3A1612);
    float weave = 0.9f + 0.1f * FastSin(p.x * 200.0f) * FastSin(p.y * 200.0f);
    Color c = Shade(Hex(0x3E1814), weave * (0.8f + 0.35f * Fbm(p.x * 5.0f, p.y * 5.0f, 3, 603u)));
    if (p.y < 0.07f)
        c = Shade(Hex(0x2A221A), 0.9f);
    // Brushed paint: rough edges from noise on the distance.
    float brush = 0.04f * (ValueNoise(p.x * 30.0f, p.y * 30.0f, 605u) - 0.5f);
    Vec2 q = {(p.x - 0.5f) * 2.0f, (p.y - 0.42f) * 2.0f};
    float skull = SdEllipse(q, Vec2{0.0f, -0.05f}, Vec2{0.55f, 0.42f});
    skull = Min(skull, SdEllipse(q, Vec2{0.0f, 0.3f}, Vec2{0.42f, 0.22f}));
    float eyes = Min(SdEllipse(q, Vec2{-0.22f, -0.02f}, Vec2{0.13f, 0.09f}),
                     SdEllipse(q, Vec2{0.22f, -0.02f}, Vec2{0.13f, 0.09f}));
    float brow = SdBox(q, Vec2{0.0f, -0.16f}, Vec2{0.5f, 0.05f}, 0.0f, 0.03f);
    float teeth = SdBox(q, Vec2{0.0f, 0.36f}, Vec2{0.3f, 0.02f});
    float shape = Max(Min(skull, brow), -Min(eyes, teeth)) + brush;
    c = Over(c, Hex(0xC8BEA4), Coverage(shape, aa * 2.0f) * 0.92f);
    float hand = SdCircle(q, Vec2{0.55f, 0.85f}, 0.1f) + brush;
    for (int f = 0; f < 4; f++)
        hand = Min(hand, SdSegment(q, Vec2{0.48f + f * 0.05f, 0.78f}, Vec2{0.42f + f * 0.07f, 0.6f}) - 0.025f + brush);
    c = Over(c, Hex(0x7A1A12), Coverage(hand, aa * 2.0f) * 0.85f);
    c.a = 1.0f;
    return c;
}

static Color BananaSkinTexel(Vec2 p, Color)
{
    Color c = Hex(PAL_BANANA);
    c = Mix(c, Hex(0xB8C040), SmoothStep(0.15f, 0.0f, p.y));
    c = Shade(c, 0.88f + 0.12f * FastSin(p.x * PI * 10.0f));
    float speck = Hash2(static_cast<int>(p.x * 40.0f), static_cast<int>(p.y * 40.0f), 523u);
    if (speck > 0.93f)
        c = Hex(0x8A5A20);
    if (p.y > 0.93f)
        c = Hex(0x3A2A18);
    return c;
}

// --- Palm impostor

ImageData MakePalmImpostorTexture()
{
    // A whole palm in a square: a thin curved trunk from the bottom centre up to the crown at 30 % from the top,
    // and a crown of fronds arching out and drooping, each frond a midrib with fine leaflets. Dark, muted greens.
    constexpr int SIZE = 128;
    Canvas canvas(SIZE, SIZE, Hex(0x2A4020, 0.0f));
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            Vec2 p = {(x + 0.5f) / SIZE * 2.0f - 1.0f, (y + 0.5f) / SIZE * 2.0f - 1.0f};
            Vec2 crown = {0.06f, -0.42f};
            float ty = Clamp((p.y - crown.y) / (1.0f - crown.y), 0.0f, 1.0f);
            float trunkX = crown.x * (1.0f - ty) * (1.0f - ty);
            float trunk = Abs(p.x - trunkX) - 0.02f;
            trunk = Max(trunk, Max(crown.y - p.y, p.y - 1.0f));
            Color c = canvas.At(x, y);
            if (trunk < 0.0f)
                c = Color{0.33f, 0.29f, 0.23f, 1.0f};
            // Eleven fronds; a texel is covered when it lies near a frond's midrib, within leaflet reach that
            // narrows toward the tip, and on a leaflet (bands slanting along the frond).
            for (int k = 0; k < 11; k++) {
                float ang = -PI * (0.98f - k * 0.096f) + 0.05f * FastSin(k * 2.3f);
                Vec2 dir = {FastCos(ang), FastSin(ang)};
                float out = Abs(dir.x);
                Vec2 tip = {crown.x + dir.x * 0.9f, crown.y + dir.y * 0.5f + 0.5f * out * out};
                Vec2 mid = {crown.x + dir.x * 0.5f, crown.y + dir.y * 0.42f + 0.05f * out};
                float d1 = SdSegment(p, crown, mid);
                float d2 = SdSegment(p, mid, tip);
                float along = Clamp(Sqrt((p.x - crown.x) * (p.x - crown.x) + (p.y - crown.y) * (p.y - crown.y)) / 0.95f,
                                    0.0f, 1.0f);
                float reach = 0.075f * FastSin(Min(along * 1.1f, 1.0f) * PI) + 0.01f;
                float d = Min(d1, d2);
                if (d > reach)
                    continue;
                float band = along * 40.0f + d * 30.0f;
                bool leaflet = band - Floor(band) < 0.7f || d < 0.012f;
                if (!leaflet)
                    continue;
                Color frond = Mix(Hex(0x2C4A22), Hex(0x4E6A30), Clamp(along + 0.3f * Hash2(k, 0, 611u), 0.0f, 1.0f));
                frond = Mix(frond, Hex(0x6E623A), SmoothStep(0.7f, 1.0f, along) * 0.5f);
                frond.a = 1.0f;
                c = frond;
                break;
            }
            canvas.At(x, y) = c;
        }
    }
    return canvas.ToImage();
}

// --- Texture

ImageData MakePropsTexture()
{
    Canvas canvas(PROPS_TEX, PROPS_TEX, Hex(0xFFFFFF));
    FillRect(canvas, PX_FROND, FrondTexel);
    FillRect(canvas, PX_BANANA_LEAF, BananaLeafTexel);
    FillRect(canvas, PX_TRUNK, TrunkTexel);
    FillRect(canvas, PX_VINES, VinesTexel);
    FillRect(canvas, PX_CANOPY, CanopyTexel);
    FillRect(canvas, PX_CANOPY_TOP, CanopyTopTexel);
    FillRect(canvas, PX_ROOF, RoofTexel);
    FillRect(canvas, PX_WALL, WallTexel);
    FillRect(canvas, PX_TIMBER, TimberTexel);
    FillRect(canvas, PX_CORRUGATED, CorrugatedTexel);
    FillRect(canvas, PX_IRON, IronTexel);
    FillRect(canvas, PX_PAINTED, PaintedTexel);
    FillRect(canvas, PX_STONE, StoneTexel);
    FillRect(canvas, PX_CARVED, CarvedTexel);
    FillRect(canvas, PX_IDOL_FACE, IdolFaceTexel);
    FillRect(canvas, PX_STRATA, StrataTexel);
    FillRect(canvas, PX_CRATE, CrateTexel);
    FillRect(canvas, PX_PLANKS, PlanksTexel);
    FillRect(canvas, PX_ROCK, RockTexel);
    FillRect(canvas, PX_FLAG, FlagTexel);
    FillRect(canvas, PX_TOWN_FLAG, TownFlagTexel);
    FillRect(canvas, PX_BANNER, BannerTexel);
    FillRect(canvas, PX_BANANA_SKIN, BananaSkinTexel);
    static const uint32_t SWATCHES[PS_COUNT] = {0xFFFFFF, 0x1A1410, 0x3E3226, 0x7A7C7E,
                                                0x7A1E1A, 0xC8A040, 0xFFE9A0, 0x9A8A62};
    for (int i = 0; i < PS_COUNT; i++) {
        for (int y = 0; y < 16; y++) {
            for (int x = 0; x < 16; x++)
                canvas.At(PX_SWATCH_X + (i % 4) * 16 + x, PX_SWATCH_Y + (i / 4) * 16 + y) = Hex(SWATCHES[i]);
        }
    }
    return canvas.ToImage();
}

} // namespace content
