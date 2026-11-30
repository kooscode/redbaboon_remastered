// Plane materials: paints the 512x512 atlas behind MakePlane's UVs (plane_shapes.h) for each livery as albedo, height
// and gloss in one pass. Every texel is traced back to its point on the airframe and painted in metres there:
// weathered paint chipped to primer and metal, panel seams, rivet rows, doped fabric over ribs with stitched tapes,
// patch plates, oily exhaust streaks, gun soot, worn markings. The height becomes the normal map (Sobel), the gloss
// its alpha. Also the propeller disc and the tileable damage texture. docs/design.md §7.
#include "content/content.h"
#include "content/emblems.h"
#include "content/machine_parts.h"
#include "content/noise.h"
#include "content/paint.h"
#include "content/plane_shapes.h"

#include <math.h>

#include <iterator>
#include <utility>

namespace content {

// Normal map strength: heights are in texels of the fuselage (about 1.6 cm).
constexpr float NORMAL_STRENGTH = 1.6f;

// The colours and wear of one livery.
struct Style {
    Livery livery;
    Airframe airframe;
    Color paint;      // main paint
    Color shade;      // the underside's paint
    Color trim;       // bone markings
    Color war;        // the pirates' war paint; the hero's anti-glare panel
    Color primer;     // under chipped paint
    Color metal;      // bare metal under the primer
    Color rust;
    float wear;       // general paint wear 0..1
    float rusty;      // rust streaks 0..1
    float gloss;      // gloss of the paint
    uint32_t seed;    // colour noise (the shape details use the airframe's seed, so pirates share a normal map)
    uint32_t shapeSeed;
};

static Style StyleOf(Livery livery)
{
    Style s;
    s.livery = livery;
    s.airframe = AirframeOf(livery);
    s.metal = Hex(0x7E7C76);
    s.shapeSeed = IsPirate(s.airframe) ? 0x9147u : 0x4E70u;
    if (livery == Livery::PLAYER_RED) {
        s.paint = Hex(0x5E1A1A);
        s.shade = Hex(0x48171A);
        s.trim = Hex(0xB9AA86);
        s.war = Hex(0x1A1716);
        s.primer = Hex(0x3E3C36);
        s.rust = Hex(0x5A3320);
        s.wear = 0.22f;
        s.rusty = 0.1f;
        s.gloss = 0.46f;
        s.seed = 11u;
    } else if (livery == Livery::PIRATE_PURPLE) {
        s.paint = Hex(0x2A2128);
        s.shade = Hex(0x231C22);
        s.trim = Hex(0xA89C80);
        s.war = Hex(0x581C1E);
        s.primer = Hex(0x5A3426);
        s.rust = Hex(0x62351F);
        s.wear = 0.42f;
        s.rusty = 0.45f;
        s.gloss = 0.34f;
        s.seed = 23u;
    } else {
        s.paint = Hex(0x3E4246);
        s.shade = Hex(0x35393C);
        s.trim = Hex(0xB2A88C);
        s.war = Hex(0x4C5232);
        s.primer = Hex(0x6A3626);
        s.rust = Hex(0x6E3C20);
        s.wear = 0.55f;
        s.rusty = 0.8f;
        s.gloss = 0.30f;
        s.seed = 37u;
    }
    return s;
}

// --- Layers

// Paint over metal at surface coordinates (a, b) in metres: mottled tone, chips through to primer and bare metal
// (recessed a little), and a wear factor 0..1 that grows the chips.
static Surface PaintedMetal(const Style& st, const Color& paint, float a, float b, float wear)
{
    float mottle = TileNoise(a * 0.35f + 1.7f, b * 0.35f);
    Color c = Shade(paint, 0.86f + 0.3f * mottle);
    Surface s{c, 0.0f, st.gloss * (0.8f + 0.4f * mottle)};
    // Some panels are worn, others hardly: the wear gathers in patches.
    float patches = 0.25f + 1.5f * SmoothStep(0.36f, 0.62f, TileNoise2(a * 0.45f + 5.0f, b * 0.45f));
    float chip = ChipMask(a * 12.0f, b * 12.0f, Clamp(wear * patches, 0.0f, 1.0f), st.seed);
    if (chip <= 0.0f)
        return s;
    float bare = ChipMask(a * 12.0f + 0.3f, b * 12.0f, Clamp(wear * patches, 0.0f, 1.0f) * 0.35f, st.seed);
    Color under = Mix(st.primer, Shade(st.metal, 0.85f + 0.3f * TileNoise2(a * 9.0f, b * 9.0f)), bare);
    s.albedo = Mix(c, under, Clamp(chip * 2.0f, 0.0f, 1.0f));
    s.height -= 0.3f * Clamp(chip * 2.0f, 0.0f, 1.0f);
    s.gloss = Lerp(s.gloss, Lerp(0.25f, 0.8f, bare), Clamp(chip * 2.0f, 0.0f, 1.0f));
    return s;
}

// Doped fabric at (a, b) metres: dope tone with a faint weave, matte.
static Surface Fabric(const Style& st, const Color& paint, float a, float b)
{
    float mottle = TileNoise(a * 0.5f - 3.3f, b * 0.5f + 1.1f);
    Color c = Shade(paint, 0.84f + 0.32f * mottle);
    return Surface{c, 0.0f, 0.18f + 0.1f * mottle};
}

// Darkens toward soot (matte).
static void Soot(Surface& s, float amount)
{
    float k = Clamp(amount, 0.0f, 1.0f);
    s.albedo = Mix(s.albedo, Hex(0x15120F), k);
    s.gloss = Lerp(s.gloss, 0.02f, k);
}

// Oily grime: dark brown, a little glossy.
static void Oil(Surface& s, float amount)
{
    float k = Clamp(amount, 0.0f, 1.0f);
    s.albedo = Mix(s.albedo, Hex(0x231A12), k);
    s.gloss = Lerp(s.gloss, 0.6f, k * 0.7f);
}

// Rust: orange-brown, rough and matte.
static void Rust(Surface& s, const Style& st, float amount, float grain)
{
    float k = Clamp(amount, 0.0f, 1.0f);
    s.albedo = Mix(s.albedo, Shade(st.rust, 0.8f + 0.4f * grain), k);
    s.gloss = Lerp(s.gloss, 0.08f, k);
    s.height += k * (grain - 0.5f) * 0.5f;
}

// Seam groove and rivet rows on both sides of a seam at distance d (metres), along coordinate a.
static float SeamHeight(float d, float a)
{
    float h = -0.8f * Groove(d, 0.011f);
    h += 0.55f * RivetRow(a, Abs(d) - 0.024f, 0.042f, 0.0085f);
    return h;
}

// A rib tape on fabric at distance d from the rib (metres), with stitching along a, over the sag between ribs
// (phase 0..1 between two ribs).
static float FabricRibHeight(float d, float a, float phase)
{
    float sag = -0.45f * FastSin(phase * PI) * FastSin(phase * PI);
    float tape = Groove(d, 0.022f);
    float stitch = 0.0f;
    if (Abs(d) < 0.016f) {
        float f = a / 0.035f - Floor(a / 0.035f);
        stitch = f < 0.35f ? 0.35f : 0.0f;
    }
    return sag * (1.0f - tape) + tape * 0.55f + stitch;
}

// Nearest value in a sorted list and the distance to it.
static float Nearest(const float* list, int count, float v)
{
    float best = 1e9f;
    for (int i = 0; i < count; i++) {
        float d = v - list[i];
        if (Abs(d) < Abs(best))
            best = d;
    }
    return best;
}

// A patch plate (or a fabric patch) in a grid of cells over (a, b) metres: returns the distance inside the patch's
// edge (negative outside) and its random tone in [0, 1).
static float PatchPlate(float a, float b, float cellA, float cellB, float chance, uint32_t seed, float& tone)
{
    int ia = static_cast<int>(Floor(a / cellA));
    int ib = static_cast<int>(Floor(b / cellB));
    if (Hash2(ia, ib, seed) > chance)
        return -1.0f;
    float ca = (ia + 0.25f + 0.5f * Hash2(ia, ib, seed + 1u)) * cellA;
    float cb = (ib + 0.25f + 0.5f * Hash2(ia, ib, seed + 2u)) * cellB;
    float ha = cellA * (0.13f + 0.17f * Hash2(ia, ib, seed + 3u));
    float hb = cellB * (0.13f + 0.17f * Hash2(ia, ib, seed + 4u));
    tone = Hash2(ia, ib, seed + 5u);
    return Min(ha - Abs(a - ca), hb - Abs(b - cb));
}

// A small round doped patch over an old bullet hole in a grid of cells (size metres): 1 inside, 0 outside.
static float BulletPatch(float a, float b, float cell, float chance, uint32_t seed)
{
    int ia = static_cast<int>(Floor(a / cell));
    int ib = static_cast<int>(Floor(b / cell));
    if (Hash2(ia, ib, seed) > chance)
        return 0.0f;
    float ca = (ia + 0.2f + 0.6f * Hash2(ia, ib, seed + 1u)) * cell;
    float cb = (ib + 0.2f + 0.6f * Hash2(ia, ib, seed + 2u)) * cell;
    float r = 0.035f + 0.03f * Hash2(ia, ib, seed + 3u);
    float d = Sqrt((a - ca) * (a - ca) + (b - cb) * (b - cb));
    return Clamp((r - d) / 0.008f, 0.0f, 1.0f);
}

// Patch plate details: the plate raised by its thickness, a rivet row 1.5 cm inside the edge.
static void ApplyPatch(Surface& s, const Style& st, float inside, float a, float b, float tone)
{
    if (inside < 0.0f)
        return;
    Color plate = tone < 0.3f ? Mix(st.metal, st.paint, 0.35f)
                              : (tone < 0.65f ? Mix(st.primer, st.paint, 0.45f) : Mix(st.paint, st.rust, 0.35f));
    float worn = 0.75f + 0.4f * TileNoise(a * 2.0f, b * 2.0f);
    s.albedo = Shade(plate, worn);
    s.gloss = tone < 0.3f ? 0.5f : 0.25f;
    s.height += 0.45f * SmoothStep(0.0f, 0.006f, inside);
    float along = a + b;
    s.height += 0.5f * RivetRow(along, inside - 0.016f, 0.04f, 0.008f);
    if (inside < 0.006f)
        s.albedo = Shade(s.albedo, 0.55f);
}

// Stencilled text (no outline) in a frame x right, y down, centred at center, glyph height in metres.
static float TextCover(Vec2 p, const char* text, Vec2 center, float glyphHeight, float stroke, float aa)
{
    // A quick reject first: text is at most 8 glyphs wide.
    if (Abs(p.y - center.y) > glyphHeight || Abs(p.x - center.x) > glyphHeight * 4.0f)
        return 0.0f;
    float unit = glyphHeight / 6.0f;
    float w = TextWidthUnits(text, 2.0f);
    Vec2 q = {(p.x - center.x) / unit + w * 0.5f, (p.y - center.y) / unit + 3.0f};
    if (q.x < -2.0f || q.y < -2.0f || q.x > w + 2.0f || q.y > 8.0f)
        return 0.0f;
    return Coverage(SdText(q, text, 2.0f) - stroke, aa / unit);
}

// --- Exhaust streaks

// The streaks behind each exhaust outlet over the fuselage: (z, theta) of the outlet's foot on the skin.
struct StreakSource {
    float z;
    float theta;
};

static const StreakSource HERO_STREAKS[2] = {{-3.05f, 2.25f}, {-3.05f, 2.6f}};
static const StreakSource PIRATE_STREAKS[2] = {{-1.70f, 2.05f}, {-1.55f, 2.45f}};

// Oily soot running back from the outlets, widening and fading, in long noisy streaks (both sides).
static float ExhaustStain(Airframe airframe, float z, float theta)
{
    const StreakSource* src = IsPirate(airframe) ? PIRATE_STREAKS : HERO_STREAKS;
    float at = Abs(theta);
    float total = 0.0f;
    for (int i = 0; i < 2; i++) {
        float dz = z - src[i].z;
        if (dz < -0.05f || dz > 4.5f)
            continue;
        float centre = src[i].theta - 0.08f * dz;
        float width = 0.07f + 0.06f * dz;
        float q = (at - centre) / width;
        float fade = Clamp(1.0f - dz / 4.5f, 0.0f, 1.0f) * SmoothStep(-0.05f, 0.08f, dz);
        float streak = 0.55f + 0.9f * (TileNoise(dz * 0.4f, theta * 9.0f) - 0.5f) * 2.0f;
        total += FastExp(-q * q) * fade * Clamp(streak, 0.1f, 1.2f);
    }
    return Clamp(total, 0.0f, 1.0f);
}

// --- Fuselage

static const float HERO_FRAMES[] = {-3.26f, -2.55f, -1.80f, -1.00f, 1.02f, 1.85f, 2.70f, 3.55f, 4.25f};
static const float HERO_STRINGERS[] = {-2.35f, -1.45f, -0.62f, 0.62f, 1.45f, 2.35f};
static const float PIRATE_FRAMES[] = {-2.78f, -2.20f, -1.50f, -0.80f, 0.95f};
static const float PIRATE_FABRIC_FRAMES[] = {0.95f, 1.60f, 2.30f, 3.00f, 3.55f, 4.05f};
static const float PIRATE_STRINGERS[] = {-2.2f, -1.2f, 1.2f, 2.2f};
constexpr float PIRATE_FABRIC_Z = 0.95f;

static int Count(const float* begin, const float* end)
{
    return static_cast<int>(end - begin);
}

// The cockpit's inside: dark worn paint, matte.
static Surface CockpitInside(float z, float theta)
{
    float n = TileNoise(z * 3.0f, theta * 2.0f);
    return Surface{Shade(Hex(0x2E302A), 0.7f + 0.5f * n), 0.0f, 0.15f};
}

static Surface HeroFuselage(const Style& st, const Vec3& p, float z, float theta, float arc, float cosT, int gx,
                            int gy)
{
    const FuselageDesc d = FuselageOf(Airframe::HERO);
    float side = p.x >= 0.0f ? 1.0f : -1.0f;
    float belly = SmoothStep(-0.2f, -0.6f, cosT);
    Color base = Mix(st.paint, st.shade, belly);
    // Seams and their wear: frames around, stringers along.
    float dz = Nearest(HERO_FRAMES, Count(std::begin(HERO_FRAMES), std::end(HERO_FRAMES)), z);
    float rMean = Abs(arc) / Max(Abs(theta), 1e-3f);
    float dTheta = Nearest(HERO_STRINGERS, Count(std::begin(HERO_STRINGERS), std::end(HERO_STRINGERS)), theta);
    float dArc = dTheta * rMean;
    float seamWear = Max(Groove(dz, 0.06f), Groove(dArc, 0.05f));
    float cockpitRim = 0.0f;
    {
        float ex = p.x / (d.cockpit.halfWidth + 0.25f);
        float ez = (z - d.cockpit.z) / (d.cockpit.halfLength + 0.3f);
        cockpitRim = cosT > 0.3f ? Clamp(1.2f - (ex * ex + ez * ez), 0.0f, 1.0f) : 0.0f;
    }
    float wear = st.wear * (0.1f + 1.9f * seamWear) + cockpitRim * 0.5f + belly * 0.08f;
    Surface s = PaintedMetal(st, base, z, arc, wear);
    // The black anti-glare panel ahead of the cockpit.
    float glare = (Abs(arc) < 0.2f && z < d.cockpit.z - d.cockpit.halfLength + 0.05f) ? 1.0f : 0.0f;
    if (glare > 0.0f) {
        s.albedo = Mix(s.albedo, Shade(st.war, 0.9f + 0.3f * TileNoise(z, arc * 4.0f)), 0.92f);
        s.gloss = 0.1f;
    }
    // Bone pinstripe along each side, and the markings.
    Vec2 tp = {side > 0.0f ? -z : z, -p.y};
    float stripe = Coverage(Abs(p.y - (0.22f - 0.03f * (z + 3.3f) / 8.0f)) - 0.014f, 0.01f);
    stripe *= SmoothStep(-3.2f, -3.0f, z) * SmoothStep(4.3f, 3.9f, z) * (Abs(theta) > 0.6f ? 1.0f : 0.0f);
    s.albedo = Mix(s.albedo, Shade(st.trim, 0.85f + 0.2f * TileNoise(z * 2.0f, 1.0f)), stripe * 0.9f);
    float crestCover = 0.0f;
    Vec2 cp = {(tp.x - (side > 0.0f ? -1.75f : 1.75f)) / 0.27f, (tp.y - 0.0f) / 0.27f};
    if (Abs(cp.x) < 1.9f && Abs(cp.y) < 1.2f) {
        Color c = PaintHeroCrest(s.albedo, cp, 0.016f / 0.27f, Shade(st.trim, 0.9f), Hex(0x15110E), crestCover);
        s.albedo = Mix(s.albedo, c, 0.92f);
    }
    float number = TextCover(tp, "01", Vec2{side > 0.0f ? 2.2f : -2.2f, -0.12f}, 0.24f, 0.75f, 0.016f);
    s.albedo = Mix(s.albedo, Shade(st.trim, 0.9f), number * 0.9f);
    // Kill tallies under the cockpit's left sill: bone bars in fives.
    if (side < 0.0f && z > -0.25f && z < 0.42f && p.y > 0.38f && p.y < 0.5f) {
        float k = (z + 0.25f) / 0.045f;
        int bar = static_cast<int>(Floor(k));
        float f = k - bar;
        float tally = (bar % 6 != 5 && Abs(f - 0.5f) < 0.18f) ? 1.0f : 0.0f;
        s.albedo = Mix(s.albedo, st.trim, tally * 0.85f);
    }
    // Seams, rivets, the engine access panels with their fasteners, oil-canned panels, a few dents.
    s.height += SeamHeight(dz, arc);
    s.height += SeamHeight(dArc, z);
    float at = Abs(theta);
    if (z > -2.5f && z < -1.86f && at > 0.95f && at < 1.75f) {
        float edge = Min(Min(z + 2.5f, -1.86f - z), Min(at - 0.95f, 1.75f - at) * rMean);
        s.height -= 0.7f * Groove(edge - 0.012f, 0.008f);
        float fa = Floor((z + 2.5f) / 0.16f + 0.5f) * 0.16f - 2.5f;
        float fd = Sqrt((z - fa) * (z - fa) + (edge - 0.03f) * (edge - 0.03f));
        s.height += 0.6f * Groove(fd - 0.012f, 0.006f);
    }
    s.height += (TileNoise(z * 1.5f + 7.0f, arc * 1.5f) - 0.5f) * 1.2f;
    float dent = TileNoise2(z * 2.2f, arc * 2.2f);
    s.height -= SmoothStep(0.70f, 0.78f, dent) * 1.0f;
    // Exhaust, oil and gun soot.
    if (at > 1.5f)
        Soot(s, ExhaustStain(Airframe::HERO, z, theta) * 0.85f);
    float oil = SmoothStep(2.6f, 3.0f, at) * SmoothStep(0.5f, -2.8f, z);
    if (oil > 0.0f)
        Oil(s, oil * 0.75f * (0.4f + 0.6f * TileNoise(z * 0.6f, arc * 9.0f)));
    float gun = Groove(Abs(arc) - 0.2f, 0.06f) * SmoothStep(-2.6f, -3.2f, z);
    if (gun > 0.0f)
        Soot(s, gun * 0.7f);
    if (belly > 0.0f)
        Oil(s, belly * 0.25f * TileNoise(z * 0.8f, arc * 3.0f));
    s.albedo = Mix(s.albedo, Hex(0xA8A090), Clamp(cosT, 0.0f, 1.0f) * 0.06f);
    return s;
}

static Surface PirateFuselage(const Style& st, const Vec3& p, float z, float theta, float arc, float cosT, int gx,
                              int gy)
{
    bool ace = st.airframe == Airframe::PIRATE_ACE;
    float side = p.x >= 0.0f ? 1.0f : -1.0f;
    float belly = SmoothStep(-0.2f, -0.6f, cosT);
    float rMean = Abs(arc) / Max(Abs(theta), 1e-3f);
    Color base = Mix(st.paint, st.shade, belly);
    bool fabric = z > PIRATE_FABRIC_Z;
    Surface s;
    float dz = 0.0f;
    if (fabric) {
        s = Fabric(st, base, z, arc);
        // Stringers every 0.3 rad with the fabric sagging between them; rib tapes over the frames.
        float k = theta / 0.3f;
        float phase = k - Floor(k);
        float dString = (phase < 0.5f ? phase : phase - 1.0f) * 0.3f * rMean;
        dz = Nearest(PIRATE_FABRIC_FRAMES, Count(std::begin(PIRATE_FABRIC_FRAMES), std::end(PIRATE_FABRIC_FRAMES)), z);
        s.height += -0.4f * FastSin(phase * PI) * FastSin(phase * PI) + 0.5f * Groove(dString, 0.012f);
        s.height += 0.9f * Groove(dz, 0.02f);
        float stitch = (Abs(dz) < 0.014f && (arc / 0.03f - Floor(arc / 0.03f)) < 0.35f) ? 0.4f : 0.0f;
        s.height += stitch;
        float tone = 0.0f;
        float inside = PatchPlate(z, arc, 0.55f, 0.35f, 0.22f, st.shapeSeed + 31u, tone);
        if (inside >= 0.0f) {
            s.albedo = Shade(Mix(base, st.primer, 0.1f + 0.25f * tone), 0.82f + 0.3f * tone);
            s.height += 0.25f + (Abs(inside - 0.012f) < 0.005f ? 0.35f : 0.0f);
        }
    } else {
        dz = Nearest(PIRATE_FRAMES, Count(std::begin(PIRATE_FRAMES), std::end(PIRATE_FRAMES)), z);
        float dArc = Nearest(PIRATE_STRINGERS, Count(std::begin(PIRATE_STRINGERS), std::end(PIRATE_STRINGERS)), theta) *
                     rMean;
        float wear = st.wear * (0.6f + 0.8f * Max(Groove(dz, 0.07f), Groove(dArc, 0.06f)));
        s = PaintedMetal(st, base, z, arc, wear);
        s.height += SeamHeight(dz, arc) + SeamHeight(dArc, z);
        float tone = 0.0f;
        float inside = PatchPlate(z, arc, 0.5f, 0.4f, 0.22f, st.shapeSeed + 17u, tone);
        ApplyPatch(s, st, inside, z, arc, tone);
        // Rust bleeding down from the seams and rivets.
        float streak = TileNoise(z * 7.0f, p.y * 0.8f);
        float rust = st.rusty * SmoothStep(0.55f, 0.75f, streak) * (0.3f + 0.7f * Groove(dz, 0.15f));
        Rust(s, st, rust, Grain(gx, gy, 5u));
        s.height += (TileNoise(z * 1.6f, arc * 1.6f) - 0.5f) * 1.4f;
        s.height -= SmoothStep(0.68f, 0.76f, TileNoise2(z * 2.5f, arc * 2.5f)) * 1.2f;
    }
    // War paint: crude diagonal tiger stripes on the flanks, brushed edges.
    float stripeCoord = (z * 0.9f + p.y * 1.4f) / 1.1f;
    float stripeFrac = stripeCoord - Floor(stripeCoord);
    float rough = (TileNoise(z * 3.0f, p.y * 3.0f) - 0.5f) * 0.3f;
    float war = Coverage(Abs(stripeFrac - 0.5f) - 0.17f + rough, 0.03f) * (Abs(theta) > 0.5f ? 1.0f : 0.0f);
    war *= SmoothStep(-2.7f, -2.4f, z) * (fabric ? 1.0f : 0.7f) * (1.0f - belly);
    s.albedo = Mix(s.albedo, Shade(st.war, 0.8f + 0.4f * TileNoise(z * 2.0f, arc * 2.0f)), war * 0.9f);
    // The pirates' mark aft, a crude number forward, crosses for kills under the cockpit.
    Vec2 tp = {side > 0.0f ? -z : z, -p.y};
    Vec2 mp = {(tp.x - (side > 0.0f ? -2.05f : 2.05f)) / 0.3f, (tp.y + 0.02f) / 0.3f};
    if (Abs(mp.x) < 1.2f && Abs(mp.y) < 1.5f) {
        float cover = 0.0f;
        Color c = PaintPirateMark(s.albedo, mp, 0.016f / 0.3f, Shade(st.trim, 0.9f), cover);
        s.albedo = c;
    }
    const char* number = ace ? "7" : "13";
    float wobble = (TileNoise(z * 5.0f, p.y * 5.0f) - 0.5f) * 0.6f;
    Vec2 np = {tp.x + wobble * 0.01f, tp.y};
    float num = TextCover(np, number, Vec2{side > 0.0f ? 1.6f : -1.6f, -0.18f}, 0.30f, 0.9f + wobble, 0.016f);
    s.albedo = Mix(s.albedo, Shade(st.trim, 0.85f), num * 0.9f);
    if (z > 0.05f && z < 0.75f && p.y > 0.32f && p.y < 0.44f) {
        float k = (z - 0.05f) / 0.1f;
        float f = k - Floor(k);
        float yy = (p.y - 0.38f) / 0.05f;
        float cx = (f - 0.5f) / 0.35f;
        float cross = Min(Abs(cx - yy), Abs(cx + yy));
        s.albedo = Mix(s.albedo, st.trim, (cross < 0.25f && Abs(cx) < 1.0f && Abs(yy) < 1.0f) ? 0.8f : 0.0f);
    }
    // The bare exhaust pipes scorch the flanks under them, then streak aft.
    float at = Abs(theta);
    float pipes = SmoothStep(-3.1f, -2.9f, z) * SmoothStep(-1.4f, -1.8f, z) * Groove(at - 2.25f, 0.4f);
    s.albedo = Mix(s.albedo, Hex(0x3A2E26), pipes * 0.6f);
    if (at > 1.5f)
        Soot(s, ExhaustStain(st.airframe, z, theta) * 0.9f);
    float oil = SmoothStep(2.5f, 3.0f, at) * SmoothStep(1.5f, -2.5f, z);
    if (oil > 0.0f || belly > 0.0f) {
        oil *= 0.5f + 0.5f * TileNoise(z * 0.6f, arc * 9.0f);
        Oil(s, oil * 0.8f + belly * 0.2f * TileNoise(z, arc * 3.0f));
    }
    float gun = Groove(Abs(arc) - 0.17f, 0.07f) * SmoothStep(-1.8f, -2.7f, z);
    Soot(s, gun * 0.6f);
    return s;
}

static void PaintFuselage(SurfaceAtlas& atlas, const Style& st)
{
    FuselageDesc d = FuselageOf(st.airframe);
    const AtlasRect& r = AtlasOf(st.airframe).fuselage;
    float z0 = FuselageFront(d);
    float z1 = FuselageBack(d);
    std::vector<FuselageKey> sections(r.w);
    for (int x = 0; x < r.w; x++)
        sections[x] = FuselageSection(d, Lerp(z0, z1, (x + 0.5f) / r.w));
    float e = 2.0f / d.exponent;
    for (int y = 0; y < r.h; y++) {
        float theta = FuselageThetaOfV((y + 0.5f) / r.h);
        float cs = SignedPow(FastCos(theta), e);
        float sn = SignedPow(FastSin(theta), e);
        for (int x = 0; x < r.w; x++) {
            const FuselageKey& k = sections[x];
            Vec3 p = FuselagePointFrom(d, k, cs, sn);
            float rMean = (k.halfWidth + (k.top - k.bottom) * 0.5f) * 0.5f;
            float arc = theta * rMean;
            Surface s;
            if (cs > 0.0f && CockpitDepth(d.cockpit, p.x, k.z) > 0.4f)
                s = CockpitInside(k.z, theta);
            else if (IsPirate(st.airframe))
                s = PirateFuselage(st, p, k.z, theta, arc, FastCos(theta), r.x + x, r.y + y);
            else
                s = HeroFuselage(st, p, k.z, theta, arc, FastCos(theta), r.x + x, r.y + y);
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

// --- Wings, tailplanes and fins

enum class WingKind {
    MAIN,  // the hero's wing, the pirates' lower wing
    UPPER, // the pirates' upper wing
    TAIL,
    FIN,
};

// A metal wing panel at span x, chord fraction cf: ribs with rivet rows, spar rivet rows, seams every other rib.
static float MetalWingHeight(float x, float chordM, float cf, float rootX)
{
    float ribPhase = (x - rootX) / 0.48f;
    float dRib = (ribPhase - Floor(ribPhase + 0.5f)) * 0.48f;
    int ribIndex = static_cast<int>(Floor(ribPhase + 0.5f));
    float h = 0.55f * RivetRow(chordM, Abs(dRib) - 0.0f, 0.04f, 0.0085f);
    if (ribIndex % 2 == 0)
        h += SeamHeight(dRib, chordM);
    for (int i = 0; i < 2; i++) {
        float spar = i == 0 ? 0.15f : 0.6f;
        h += 0.55f * RivetRow(x, Abs(cf - spar) * 2.0f - 0.0f, 0.045f, 0.0085f);
    }
    return h;
}

// Fabric over ribs at span x (rib spacing in metres).
static float FabricWingHeight(float x, float chordM, float rootX, float spacing)
{
    float k = (x - rootX) / spacing;
    float phase = k - Floor(k);
    float dRib = (phase < 0.5f ? phase : phase - 1.0f) * spacing;
    return FabricRibHeight(dRib, chordM, phase);
}

static Surface HeroWingTexel(const Style& st, WingKind kind, const WingDesc& w, float x, float cf, bool top, float z,
                             float chord)
{
    float chordM = cf * chord;
    float hinge = kind == WingKind::TAIL ? ELEVATOR_HINGE : (kind == WingKind::FIN ? RUDDER_HINGE : AILERON_HINGE);
    bool control = cf > hinge && (kind != WingKind::MAIN || x > AileronStart(Airframe::HERO));
    Color base = top || kind == WingKind::FIN ? st.paint : st.shade;
    Surface s;
    if (control) {
        s = Fabric(st, base, x, chordM);
        s.height += FabricWingHeight(x, chordM, w.rootX, 0.24f);
        s.height -= 0.9f * Groove((cf - hinge) * chord, 0.012f);
    } else {
        float le = SmoothStep(0.08f, 0.0f, cf);
        float walk = (kind == WingKind::MAIN && top && x < 1.35f && cf > 0.12f && cf < 0.72f) ? 1.0f : 0.0f;
        s = PaintedMetal(st, base, x, z, st.wear * (0.15f + 2.5f * le) + walk * 0.6f);
        s.height += MetalWingHeight(x, chordM, cf, w.rootX);
        if (walk > 0.0f) {
            float grit = Grain(static_cast<int>(x * 70.0f), static_cast<int>(z * 70.0f), 3u);
            s.albedo = Mix(s.albedo, Shade(Hex(0x24211E), 0.8f + 0.4f * grit), 0.85f);
            s.height += grit * 0.6f;
            s.gloss = 0.05f;
        }
        s.height += (TileNoise(x * 1.2f + 5.0f, z * 1.2f) - 0.5f) * 1.0f;
    }
    // Wing crest on the upper surfaces; the gun port's soot; mud under the gear.
    if (kind == WingKind::MAIN) {
        if (top) {
            float lead = WingLeadZ(w, 4.0f);
            Vec2 q = {(z - (lead + WingChord(w, 4.0f) * 0.45f)) / 0.26f, (x - 4.0f) / 0.26f};
            if (Abs(q.x) < 1.9f && Abs(q.y) < 1.2f) {
                float cover = 0.0f;
                Color c = PaintHeroCrest(s.albedo, Vec2{q.y, q.x}, 0.02f / 0.26f, Shade(st.trim, 0.9f),
                                         Hex(0x15110E), cover);
                s.albedo = Mix(s.albedo, c, 0.9f);
            }
        }
        float gun = Groove(x - 2.3f, 0.05f + 0.1f * cf) * SmoothStep(0.7f, 0.0f, cf);
        Soot(s, gun * 0.8f);
        if (!top)
            Oil(s, Groove(x - 1.6f, 0.5f) * SmoothStep(0.2f, 0.5f, cf) * 0.4f * TileNoise(x * 4.0f, z * 4.0f));
    }
    if (kind == WingKind::FIN && cf < hinge) {
        float tipBand = Coverage(Abs(x - 1.15f) - 0.07f, 0.02f);
        s.albedo = Mix(s.albedo, Shade(st.trim, 0.9f), tipBand * 0.9f);
    }
    return s;
}

static Surface PirateWingTexel(const Style& st, WingKind kind, const WingDesc& w, float x, float cf, bool top, float z,
                               float chord, float v)
{
    float chordM = cf * chord;
    Color base = top || kind == WingKind::FIN ? st.paint : st.shade;
    float hinge = kind == WingKind::TAIL ? ELEVATOR_HINGE : (kind == WingKind::FIN ? RUDDER_HINGE : AILERON_HINGE);
    Surface s;
    bool sheet = cf < 0.13f && kind != WingKind::FIN;
    if (sheet) {
        s = PaintedMetal(st, base, x, z, st.wear * (1.0f + 2.0f * SmoothStep(0.06f, 0.0f, cf)));
        s.height += 0.55f * RivetRow(x, (0.13f - cf) * chord - 0.015f, 0.045f, 0.0085f);
        float streak = TileNoise(x * 6.0f, z * 0.8f);
        Rust(s, st, st.rusty * SmoothStep(0.6f, 0.78f, streak), TileNoise2(x * 20.0f, z * 20.0f));
    } else {
        s = Fabric(st, base, x, chordM);
        // Fin ribs in its own parameters (v from the tip), so both pirate fins paint the same relief.
        if (kind == WingKind::FIN)
            s.height += FabricWingHeight(v * 1.2f, chordM, 0.0f, 0.2f);
        else
            s.height += FabricWingHeight(x, chordM, w.rootX, 0.3f);
        float tone = 0.0f;
        float inside = PatchPlate(x, chordM, 0.7f, 0.55f, 0.3f, st.shapeSeed + 47u + static_cast<uint32_t>(kind),
                                  tone);
        if (inside >= 0.0f) {
            s.albedo = Shade(Mix(base, st.primer, 0.1f + 0.25f * tone), 0.8f + 0.3f * tone);
            s.height += 0.2f + (Abs(inside - 0.012f) < 0.005f ? 0.4f : 0.0f);
        }
        // Old bullet holes, patched over with small dark doped discs.
        float hole = BulletPatch(x, chordM, 0.35f, 0.12f, st.shapeSeed + 91u + static_cast<uint32_t>(kind));
        if (hole > 0.0f) {
            s.albedo = Mix(s.albedo, Shade(base, 0.55f), hole * 0.8f);
            s.height += 0.35f * hole;
        }
    }
    if (cf > hinge && (kind != WingKind::UPPER || x > AileronStart(st.airframe)) && kind != WingKind::MAIN)
        s.height -= 0.9f * Groove((cf - hinge) * chord, 0.012f);
    if (kind == WingKind::UPPER && cf > AILERON_HINGE && x > AileronStart(st.airframe))
        s.height -= 0.9f * Groove((cf - AILERON_HINGE) * chord, 0.012f);
    // War paint across the upper wing's top, the mark near its tips; grime underneath.
    if (kind == WingKind::UPPER && top) {
        float k = (x * 1.1f + z * 0.6f) / 1.3f;
        float f = k - Floor(k);
        float rough = (TileNoise(x * 2.5f, z * 2.5f) - 0.5f) * 0.3f;
        float war = Coverage(Abs(f - 0.5f) - 0.16f + rough, 0.03f);
        s.albedo = Mix(s.albedo, Shade(st.war, 0.85f + 0.3f * TileNoise(x, z)), war * 0.85f);
        Vec2 q = {(z - (WingLeadZ(w, 3.9f) + WingChord(w, 3.9f) * 0.5f)) / 0.34f, (x - 3.9f) / 0.34f};
        if (Abs(q.x) < 1.3f && Abs(q.y) < 1.4f) {
            float cover = 0.0f;
            s.albedo = PaintPirateMark(s.albedo, Vec2{q.y, q.x}, 0.025f / 0.34f, Shade(st.trim, 0.9f), cover);
        }
    }
    if (kind == WingKind::FIN && st.airframe == Airframe::PIRATE_ACE) {
        float bands = Max(Coverage(Abs(v - 0.16f) - 0.04f, 0.02f), Coverage(Abs(v - 0.3f) - 0.02f, 0.02f));
        s.albedo = Mix(s.albedo, Shade(st.trim, 0.85f), bands * 0.85f);
    } else if (kind == WingKind::FIN) {
        Vec2 q = {(cf - 0.45f) * chord / 0.32f, (v - 0.45f) * 1.3f / 0.32f};
        if (Abs(q.x) < 1.3f && Abs(q.y) < 1.4f) {
            float cover = 0.0f;
            s.albedo = PaintPirateMark(s.albedo, q, 0.03f / 0.32f, Shade(st.trim, 0.9f), cover);
        }
    }
    if (!top && kind != WingKind::FIN)
        Oil(s, 0.35f * TileNoise(x * 0.8f, z * 2.0f) * SmoothStep(2.5f, 0.5f, x));
    return s;
}

static void PaintWing(SurfaceAtlas& atlas, const Style& st, const AtlasRect& r, const WingDesc& w, WingKind kind,
                      bool top)
{
    if (r.w == 0)
        return;
    // The span runs along u (wings) or v (fins): its position, chord and leading edge per column (or row).
    bool fin = kind == WingKind::FIN;
    int samples = fin ? r.h : r.w;
    std::vector<float> spans(samples);
    std::vector<float> chords(samples);
    std::vector<float> leads(samples);
    for (int i = 0; i < samples; i++) {
        float f = (i + 0.5f) / samples;
        float span = WingSpanX(w, WingSpanT(fin ? 1.0f - f : f));
        spans[i] = span;
        chords[i] = WingChord(w, span);
        leads[i] = WingLeadZ(w, span);
    }
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            int i = fin ? y : x;
            float cf = fin ? u : v;
            float z = leads[i] + cf * chords[i];
            Surface s = IsPirate(st.airframe) ? PirateWingTexel(st, kind, w, spans[i], cf, top, z, chords[i], v)
                                              : HeroWingTexel(st, kind, w, spans[i], cf, top, z, chords[i]);
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

// --- Cowling, pods, struts, engine, propeller, glass, scarf

static void PaintCowl(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).cowl;
    bool pirate = IsPirate(st.airframe);
    float lip0 = pirate ? 0.42f : 0.55f;
    float lip1 = pirate ? 0.62f : 0.75f;
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            float theta = u * 2.0f * PI;
            float a = theta > PI ? theta - 2.0f * PI : theta;
            float arc = a * 0.78f;
            float lower = SmoothStep(0.4f, -0.6f, FastCos(theta));
            Surface s;
            if (v > lip1) {
                // Inside: heat-darkened, sooty.
                s = Surface{Shade(Hex(0x2A2624), 0.7f + 0.5f * TileNoise(arc * 3.0f, v * 4.0f)), 0.0f, 0.12f};
            } else if (v > lip0) {
                // The lip: bare worn steel (hero), rust (pirates).
                s = PaintedMetal(st, pirate ? st.paint : st.metal, arc, v * 2.0f, pirate ? 0.9f : 0.0f);
                s.gloss = pirate ? 0.3f : 0.8f;
                if (pirate)
                    Rust(s, st, st.rusty * TileNoise(arc * 4.0f, v * 6.0f), TileNoise2(arc * 20.0f, v * 20.0f));
            } else {
                float back = v / lip0;
                s = PaintedMetal(st, st.paint, arc, v * 1.2f, st.wear * (0.8f + 1.5f * lower * back));
                // Panel seams with fasteners (four panels), a rivet row at the back edge.
                float q = u * 4.0f + 0.5f;
                float dSeam = (q - Floor(q) - 0.5f) * 0.78f * 2.0f * PI / 4.0f;
                s.height += SeamHeight(dSeam, v * 0.9f) * 0.6f;
                s.height -= 0.6f * Groove(Abs(dSeam) - 0.035f, 0.007f) *
                            (Abs((v * 6.0f - Floor(v * 6.0f)) - 0.5f) < 0.2f ? 1.0f : 0.0f);
                s.height += 0.55f * RivetRow(arc, (v - 0.03f) * 1.0f, 0.04f, 0.009f);
                if (!pirate && Abs(Abs(a) - 0.26f) < 0.07f) {
                    s.albedo = Shade(s.albedo, 0.35f);
                    s.height -= 1.0f;
                }
                if (pirate) {
                    // A shark's mouth painted round the ring's lower half: black with bone teeth.
                    float mouth = SmoothStep(-0.25f, -0.45f, FastCos(theta));
                    if (mouth > 0.0f) {
                        float k = Abs(a) / 0.16f;
                        float tooth = Abs(k - Floor(k) - 0.5f) * 2.0f;
                        float vv = (v - 0.1f) / (lip0 - 0.15f);
                        bool upper = vv > 1.0f - (1.0f - tooth) * 0.45f;
                        bool lowerTooth = vv < (1.0f - tooth) * 0.45f;
                        Color m = Hex(0x14100E);
                        if (upper || lowerTooth)
                            m = Shade(st.trim, 0.85f);
                        float rough = (TileNoise(a * 6.0f, v * 8.0f) - 0.5f) * 0.4f;
                        s.albedo = Mix(s.albedo, m, Clamp(mouth * 1.5f + rough, 0.0f, 1.0f) * 0.92f);
                    }
                    Rust(s, st, st.rusty * 0.6f * SmoothStep(0.6f, 0.75f, TileNoise(arc * 6.0f, v * 1.5f)),
                         TileNoise2(arc * 20.0f, v * 20.0f));
                }
                // Exhaust and oil underneath, running back.
                Oil(s, lower * (1.0f - back * 0.6f) * 0.55f * TileNoise(arc * 8.0f, v));
            }
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

static void PaintPod(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).pod;
    bool pirate = IsPirate(st.airframe);
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            float theta = (u - 0.5f) * 2.0f * PI;
            float a = theta * 0.15f;
            float b = v * 1.15f;
            float lower = SmoothStep(0.0f, -0.8f, FastCos(theta));
            Surface s = PaintedMetal(st, pirate ? Mix(st.paint, Hex(0x2A2A2A), 0.4f) : st.paint, a, b,
                                     st.wear * (1.0f + lower));
            float dTop = (u - 0.5f) * 0.94f;
            s.height += SeamHeight(dTop, b) + SeamHeight(Min(u, 1.0f - u) * 0.94f, b);
            s.height += SeamHeight((v - 0.3f) * 1.15f, a);
            if (!pirate)
                Oil(s, lower * SmoothStep(0.3f, 1.0f, v) * 0.8f * TileNoise(a * 30.0f, b * 6.0f));
            else
                Soot(s, SmoothStep(0.15f, 0.0f, v) * 0.8f);
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

static void PaintStrut(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).strut;
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            float leading = Groove(u - 0.5f, 0.2f);
            Surface s = PaintedMetal(st, st.paint, u * 0.3f, v * 1.5f, st.wear * (1.0f + 1.5f * leading));
            if (IsPirate(st.airframe))
                Rust(s, st, st.rusty * SmoothStep(0.55f, 0.72f, TileNoise(u * 3.0f, v * 4.0f)),
                     TileNoise2(u * 9.0f, v * 30.0f));
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

// One cylinder: the steel barrel's fine fins (v 0..0.5), the cast head's deeper fins (v 0.5..1), soot and heat.
static void PaintCylinder(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).cylinder;
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        bool head = v >= 0.5f;
        float local = head ? (v - 0.5f) * 2.0f : v * 2.0f;
        float fins = head ? 12.0f : 15.0f;
        float f = local * fins - Floor(local * fins);
        float fin = FastSin(f * PI);
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            float n = TileNoise(u * 3.0f, v * 3.0f);
            Color metal = head ? Mix(Hex(0x7E7A72), Hex(0x8A6A44), SmoothStep(0.6f, 1.0f, local) * 0.5f)
                               : Hex(0x34322F);
            Surface s{Shade(metal, 0.75f + 0.45f * n), (fin - 0.5f) * (head ? 2.4f : 1.8f), head ? 0.45f : 0.55f};
            s.albedo = Mix(s.albedo, Hex(0x15120F), (1.0f - fin) * 0.55f);
            if (IsPirate(st.airframe))
                Oil(s, 0.35f * TileNoise2(u * 4.0f, v * 4.0f));
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

// Blade: u from root to tip, v around the section (0..0.5 the back face toward the cockpit, 0.5..1 the front).
static void PaintBlade(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).blade;
    bool pirate = IsPirate(st.airframe);
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        bool back = v < 0.5f;
        float edge = Min(Min(Abs(v), Abs(v - 0.5f)), Abs(v - 1.0f));
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            Surface s;
            if (u < 0.16f) {
                s = Surface{Shade(Hex(0x3A3936), 0.8f + 0.4f * TileNoise(u * 4.0f, v * 2.0f)), 0.0f, 0.6f};
            } else if (pirate) {
                s = PaintedMetal(st, Hex(0x3A3430), u * 1.4f, v * 0.3f, 0.5f + 2.0f * SmoothStep(0.06f, 0.0f, edge));
            } else if (back) {
                s = Surface{Shade(Hex(0x1C1B1A), 0.85f + 0.3f * TileNoise(u * 3.0f, v * 3.0f)), 0.0f, 0.12f};
            } else {
                float streak = TileNoise(u * 1.5f, v * 12.0f);
                s = Surface{Shade(Hex(0x8C8A84), 0.8f + 0.35f * streak), 0.0f, 0.75f};
            }
            if (u > 0.88f) {
                float worn = ChipMask(u * 8.0f, v * 4.0f, 0.4f, st.seed + 3u);
                s.albedo = Mix(Shade(Hex(0xB09A58), 0.85f + 0.2f * TileNoise(u * 9.0f, v)), st.metal, worn);
                s.gloss = 0.35f;
            }
            if (edge < 0.04f && u > 0.16f) {
                s.albedo = Mix(s.albedo, st.metal, 0.5f);
                s.gloss = 0.8f;
            }
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

// Spinner: u around, v from the tip back to the base plate.
static void PaintSpinner(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).spinner;
    bool pirate = IsPirate(st.airframe);
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            Surface s = PaintedMetal(st, pirate ? Hex(0x2E2A28) : st.paint, u * 1.2f, v * 0.5f, st.wear * 1.4f);
            if (!pirate && v < 0.16f) {
                s.albedo = Shade(st.metal, 0.9f + 0.2f * TileNoise(u * 4.0f, v * 4.0f));
                s.gloss = 0.85f;
            }
            if (pirate && st.airframe == Airframe::PIRATE_ACE && v < 0.8f) {
                float k = u * 2.0f + v * 1.5f;
                float f = k - Floor(k);
                s.albedo = Mix(s.albedo, Shade(st.trim, 0.85f), f < 0.4f ? 0.85f : 0.0f);
            }
            if (pirate)
                Rust(s, st, st.rusty * 0.5f * TileNoise(u * 5.0f, v * 3.0f), TileNoise2(u * 30.0f, v * 30.0f));
            s.height += v > 0.8f ? 0.6f * RivetRow(u * 1.2f, (v - 0.86f) * 0.5f, 0.05f, 0.01f) : 0.0f;
            atlas.Set(r.x + x, r.y + y, s);
        }
    }
}

// Glass: pale, alpha ~0.3 with a reflection streak and grime toward the frame.
static void PaintGlass(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).glass;
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            float s1 = (u * 2.5f + v * 1.1f - 1.2f) / 0.1f;
            float streak = FastExp(-s1 * s1) * 0.35f;
            float edge = Min(Min(u * 4.0f, (1.0f - u) * 4.0f), Min(v, 1.0f - v)) ;
            float grime = SmoothStep(0.12f, 0.0f, edge) * 0.5f + 0.15f * TileNoise(u * 4.0f, v * 4.0f);
            Color c = Mix(Hex(0xB8C6C2), Hex(0x3A3428), Clamp(grime, 0.0f, 1.0f));
            c = Mix(c, Hex(0xF0EEE6), streak);
            c.a = Clamp(0.24f + streak + grime * 0.5f, 0.0f, 0.85f);
            atlas.Set(r.x + x, r.y + y, Surface{c, 0.0f, 1.0f});
        }
    }
}

static void PaintScarf(SurfaceAtlas& atlas, const Style& st)
{
    const AtlasRect& r = AtlasOf(st.airframe).scarf;
    for (int y = 0; y < r.h; y++) {
        float v = (y + 0.5f) / r.h;
        for (int x = 0; x < r.w; x++) {
            float u = (x + 0.5f) / r.w;
            float weave = ((x + y) % 2 == 0) ? 0.3f : -0.3f;
            float fold = FastSin(u * PI * 3.0f + v * 7.0f);
            Color c = Shade(Hex(0x7E1A1A), 0.82f + 0.12f * fold + 0.1f * TileNoise(u * 3.0f, v * 6.0f));
            float h = weave + fold * 1.5f;
            if (v > 0.9f) {
                float fringe = static_cast<float>((x / 2) % 2);
                c = Shade(c, 0.7f + 0.3f * fringe);
                h += fringe * 0.8f;
            }
            atlas.Set(r.x + x, r.y + y, Surface{c, h, 0.05f});
        }
    }
}

// The material patches.
static Surface MaterialTexel(const Style& st, int material, int x, int y, float u, float v)
{
    float n = TileNoise(u * 2.0f + material, v * 2.0f);
    float g = Grain(x, y, static_cast<uint32_t>(material) + 7u);
    switch (material) {
    case PM_DARK_METAL:
        return Surface{Shade(Hex(0x2C2D2E), 0.8f + 0.4f * n), (g - 0.5f) * 0.3f, 0.55f};
    case PM_STEEL:
        return Surface{Shade(Hex(0x8E8E8A), 0.8f + 0.35f * n), (g - 0.5f) * 0.2f, 0.85f};
    case PM_RUBBER:
        return Surface{Shade(Hex(0x1E1D1C), 0.85f + 0.3f * n), (v * 8.0f - Floor(v * 8.0f) < 0.5f) ? 0.6f : -0.6f,
                       0.08f};
    case PM_LEATHER:
        return Surface{Shade(Hex(0x6A4C34), 0.75f + 0.5f * n), (TileNoise2(u * 5.0f, v * 5.0f) - 0.5f) * 3.0f, 0.3f};
    case PM_FUR: {
        float strand = TileNoise2(u * 12.0f, v * 2.0f);
        return Surface{Shade(Hex(0xB4AA94), 0.6f + 0.7f * strand), strand * 2.5f, 0.04f};
    }
    case PM_SKIN:
        return Surface{Shade(Hex(0xA49890), 0.85f + 0.3f * n), (g - 0.5f) * 0.4f, 0.3f};
    case PM_BRASS:
        return Surface{Shade(Hex(0x9C7E3C), 0.75f + 0.45f * n), 0.0f, 0.85f};
    case PM_LENS:
        return Surface{Hex(0x141C20), 0.0f, 1.0f};
    case PM_EXHAUST: {
        Color c = Mix(Hex(0x4E2C1A), Hex(0x2A2420), n);
        c = Mix(c, Hex(0x3C3A44), SmoothStep(0.55f, 0.7f, TileNoise2(u * 3.0f, v * 3.0f)) * 0.6f);
        return Surface{Shade(c, 0.8f + 0.4f * g), (g - 0.5f) * 1.2f, 0.15f};
    }
    case PM_COCKPIT:
        return Surface{Shade(Hex(0x34362E), 0.8f + 0.4f * n), 0.0f, 0.2f};
    case PM_PAINT:
        return PaintedMetal(st, st.paint, u * 0.8f, v * 0.8f, st.wear);
    case PM_TRIM:
        return PaintedMetal(st, st.trim, u * 0.8f, v * 0.8f, st.wear);
    case PM_WIRE:
        return Surface{Hex(0x8A8A86), 0.0f, 0.8f};
    case PM_BLACK:
        return Surface{Shade(Hex(0x131211), 0.85f + 0.3f * n), 0.0f, 0.04f};
    case PM_WHITE:
        return Surface{Hex(0xC8C8C8), 0.0f, 0.3f};
    case PM_CLOTH:
        return Surface{Shade(Hex(0xD0CCC4), 0.8f + 0.3f * n), ((x + y) % 2 == 0) ? 0.3f : -0.3f, 0.05f};
    case PM_RUST: {
        Surface s{Shade(st.rust, 0.7f + 0.5f * n), (g - 0.5f) * 1.5f, 0.1f};
        return s;
    }
    default:
        return Surface{Hex(0xFF00FF), 0.0f, 0.0f};
    }
}

static void PaintMaterials(SurfaceAtlas& atlas, const Style& st)
{
    for (int m = 0; m < PM_COUNT; m++) {
        AtlasRect r = MaterialRect(m);
        for (int y = 0; y < r.h; y++) {
            for (int x = 0; x < r.w; x++) {
                Surface s = MaterialTexel(st, m, r.x + x, r.y + y, (x + 0.5f) / r.w, (y + 0.5f) / r.h);
                atlas.Set(r.x + x, r.y + y, s);
            }
        }
    }
}

// --- The atlas

static SurfaceAtlas PaintPlane(Livery livery)
{
    Style st = StyleOf(livery);
    const PlaneAtlas& a = AtlasOf(st.airframe);
    SurfaceAtlas atlas(PLANE_TEX, st.seed);
    PaintFuselage(atlas, st);
    const WingDesc& main = MainWingOf(st.airframe);
    PaintWing(atlas, st, a.wingTop, main, WingKind::MAIN, true);
    PaintWing(atlas, st, a.wingBottom, main, WingKind::MAIN, false);
    PaintWing(atlas, st, a.upperTop, PIRATE_UPPER, WingKind::UPPER, true);
    PaintWing(atlas, st, a.upperBottom, PIRATE_UPPER, WingKind::UPPER, false);
    PaintWing(atlas, st, a.tailTop, TailOf(st.airframe), WingKind::TAIL, true);
    PaintWing(atlas, st, a.tailBottom, TailOf(st.airframe), WingKind::TAIL, false);
    PaintWing(atlas, st, a.fin, FinOf(st.airframe), WingKind::FIN, true);
    PaintCowl(atlas, st);
    PaintPod(atlas, st);
    PaintStrut(atlas, st);
    PaintCylinder(atlas, st);
    PaintBlade(atlas, st);
    PaintSpinner(atlas, st);
    PaintGlass(atlas, st);
    PaintScarf(atlas, st);
    PaintMaterials(atlas, st);
    return atlas;
}

// What is left of the last painting for the map not yet asked for: the albedo, or the height and gloss the normal
// map is made from (so the Sobel pass only runs when the normal map is wanted).
struct PlaneMapCache {
    bool valid = false;
    Livery livery = Livery::PLAYER_RED;
    bool hasNormal = false; // the height and gloss are kept (else the albedo)
    ImageData albedo;
    std::vector<float> height;
    std::vector<uint8_t> gloss;
};

static PlaneMapCache g_planeMapCache;

static ImageData PlaneMap(Livery livery, bool normal)
{
    PlaneMapCache& c = g_planeMapCache;
    if (c.valid && c.livery == livery && c.hasNormal == normal) {
        c.valid = false;
        if (!normal)
            return std::move(c.albedo);
        ImageData out = NormalFromHeight(c.height, c.gloss, PLANE_TEX, PLANE_TEX, NORMAL_STRENGTH, false);
        std::vector<float>().swap(c.height);
        std::vector<uint8_t>().swap(c.gloss);
        return out;
    }
    SurfaceAtlas atlas = PaintPlane(livery);
    c.valid = true;
    c.livery = livery;
    c.hasNormal = !normal;
    if (normal) {
        ImageData out = atlas.NormalMap(NORMAL_STRENGTH, false);
        c.albedo = atlas.Albedo();
        std::vector<float>().swap(c.height);
        std::vector<uint8_t>().swap(c.gloss);
        return out;
    }
    c.albedo = ImageData();
    c.height.swap(atlas.height);
    c.gloss.swap(atlas.gloss);
    return atlas.Albedo();
}

ImageData MakePlaneTexture(Livery livery)
{
    return PlaneMap(livery, false);
}

ImageData MakePlaneNormalMap(Livery livery)
{
    return PlaneMap(livery, true);
}

// --- Propeller disc

ImageData MakePropellerTexture()
{
    // The blades' swept disc: faint dark-grey translucency, denser toward the shank, a dull tip-stripe ring near the
    // rim, a soft rim, and slight concentric banding from the blade's changing chord.
    constexpr int SIZE = 128;
    Canvas canvas(SIZE, SIZE, Color{0.2f, 0.19f, 0.18f, 0.0f});
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float px = (x + 0.5f) / SIZE * 2.0f - 1.0f;
            float py = (y + 0.5f) / SIZE * 2.0f - 1.0f;
            float r = Sqrt(px * px + py * py);
            if (r >= 1.0f)
                continue;
            float ang = FastAtan2(py, px);
            float chord = 0.13f + 0.06f * FastSin(Clamp(r * 1.4f, 0.0f, 1.0f) * PI * 0.5f);
            float alpha = chord * (1.0f - SmoothStep(0.86f, 1.0f, r)) * SmoothStep(0.06f, 0.14f, r);
            alpha *= 0.92f + 0.08f * FastSin(ang * 3.0f + r * 4.0f);
            alpha *= 0.95f + 0.1f * (Grain(x, y, 77u) - 0.5f);
            Color c = Color{0.2f, 0.19f, 0.18f, 0.0f};
            float tip = Coverage(Abs(r - 0.93f) - 0.035f, 0.016f);
            c = Mix(c, Color{0.62f, 0.55f, 0.36f, 0.0f}, tip);
            c.a = Clamp(alpha + tip * 0.12f, 0.0f, 1.0f);
            canvas.At(x, y) = c;
        }
    }
    return canvas.ToImage();
}

// --- Damage

ImageData MakeDamageTexture()
{
    // Bullet holes on a tiling cell grid: each a black hole in a ring of torn bare metal, a halo of soot, blistered
    // scorched paint farther out. The alpha is the order the damage appears in: the distance from the nearest hole
    // (warped by noise) and a large-scale clumping (some holes come first), ranked so 0..255 cover the area evenly.
    constexpr int SIZE = 256;
    constexpr int CELLS = 6;
    std::vector<float> order(static_cast<size_t>(SIZE) * SIZE);
    std::vector<float> dist(static_cast<size_t>(SIZE) * SIZE);
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float fx = (x + 0.5f) / SIZE * CELLS;
            float fy = (y + 0.5f) / SIZE * CELLS;
            float f1 = 0.0f;
            float f2 = 0.0f;
            Cellular(fx, fy, 0xDA4Au, CELLS, f1, f2);
            // The noise tables tile every 8 units: 6 cells map onto 8 (clumps) or 16 (ragged edges) of them.
            float warp = TileNoise2(fx * 16.0f / CELLS, fy * 16.0f / CELLS);
            float clump = TileNoise(fx * 8.0f / CELLS + 2.0f, fy * 8.0f / CELLS);
            size_t i = static_cast<size_t>(y) * SIZE + x;
            dist[i] = f1;
            order[i] = f1 * 0.35f + (warp - 0.44f) * 1.0f - (clump - 0.44f) * 3.5f + (1.0f - (f2 - f1)) * 0.04f;
        }
    }
    // Rank the order values: a counting sort over 4096 bins is enough.
    constexpr int BINS = 4096;
    float lo = 1e9f;
    float hi = -1e9f;
    for (float v : order) {
        lo = Min(lo, v);
        hi = Max(hi, v);
    }
    std::vector<int> histogram(BINS + 1, 0);
    float scale = BINS / Max(hi - lo, 1e-6f);
    for (float v : order)
        histogram[static_cast<int>((v - lo) * scale)]++;
    std::vector<float> rank(BINS + 1);
    int running = 0;
    for (int b = 0; b <= BINS; b++) {
        rank[b] = (running + histogram[b] * 0.5f) / static_cast<float>(order.size());
        running += histogram[b];
    }
    ImageData img;
    img.width = SIZE;
    img.height = SIZE;
    img.pixels.resize(order.size());
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            size_t i = static_cast<size_t>(y) * SIZE + x;
            float d = dist[i];
            float r = rank[static_cast<int>((order[i] - lo) * scale)];
            float n = TileNoise(x * 16.0f / SIZE, y * 16.0f / SIZE);
            float g = Grain(x, y, 0xDA6Cu);
            Color c;
            if (d < 0.07f + 0.03f * n) {
                c = Hex(0x080605);
            } else if (d < 0.12f + 0.05f * n) {
                c = Shade(Hex(0x8C8880), 0.7f + 0.5f * g);
            } else if (r < 0.45f) {
                c = Shade(Hex(0x161210), 0.7f + 0.6f * n);
            } else {
                float blister = SmoothStep(0.45f, 0.7f, TileNoise2(x * 24.0f / SIZE, y * 24.0f / SIZE));
                c = Mix(Hex(0x3A2418), Hex(0x6A4A2C), blister * (0.6f + 0.4f * g));
                c = Mix(c, Hex(0x161210), SmoothStep(0.75f, 0.45f, r) * 0.7f);
            }
            img.pixels[i] = PackARGB(c.r, c.g, c.b, r);
        }
    }
    return img;
}

} // namespace content
