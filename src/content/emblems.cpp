// Emblems painted on several textures: banana, gorilla skull, pirate insignia, baboon face, roundel
// (docs/design.md §7).
#include "content/emblems.h"

#include "content/machine_parts.h"

#include <math.h>

namespace content {

// --- Banana

// Distance to a banana: a tapered arc from (-1, 0) to (1, 0) bulging downward, thickness ~0.36.
static float SdBanana(Vec2 p)
{
    // Arc of radius R around a centre above the banana; angles span the banana's length.
    constexpr float R = 1.6f;
    constexpr float CY = -1.25f;
    constexpr float HALF_ANGLE = 0.72f;
    float dx = p.x;
    float dy = p.y - CY;
    float ang = FastAtan2(dx, dy);
    float k = Clamp(ang / HALF_ANGLE, -1.0f, 1.0f);
    float a = k * HALF_ANGLE;
    Vec2 onArc = {R * FastSin(a), CY + R * FastCos(a)};
    float d = Sqrt((p.x - onArc.x) * (p.x - onArc.x) + (p.y - onArc.y) * (p.y - onArc.y));
    float thick = 0.2f * Sqrt(Max(1.0f - k * k * k * k, 0.0f)) + 0.02f;
    return d - thick;
}

Color PaintBanana(Color dst, Vec2 p, float aa)
{
    Color ink = Hex(PAL_INK);
    Color yellow = Hex(PAL_BANANA);
    float d = SdBanana(p);
    float stem = SdBox(p, Vec2{-1.15f, -0.14f}, Vec2{0.14f, 0.055f}, 0.72f, 0.03f);
    dst = Over(dst, ink, Coverage(Min(d, stem) - 0.07f, aa));
    dst = Over(dst, Hex(0x6A4A22), Coverage(stem, aa));
    // Shading: darker toward the inner (upper) curve, a highlight band along the outer one.
    float r = Sqrt(p.x * p.x + (p.y + 1.25f) * (p.y + 1.25f));
    float across = Clamp((r - 1.6f) / 0.2f, -1.0f, 1.0f);
    Color body = Mix(Hex(0xE0A21E), yellow, Clamp(across * 0.5f + 0.7f, 0.0f, 1.0f));
    dst = Over(dst, body, Coverage(d, aa));
    float hl = Abs(r - 1.68f) - 0.035f;
    dst = Over(dst, Hex(0xFFF2B0, 0.85f), Coverage(Max(hl, d + 0.05f), aa) * Clamp(1.0f - Abs(p.x), 0.0f, 1.0f));
    float tip = SdCircle(p, Vec2{1.07f, -0.05f}, 0.07f);
    dst = Over(dst, Hex(0x3A2A18), Coverage(Max(tip, d), aa));
    return dst;
}

// --- Gorilla skull

Color PaintGorillaSkull(Color dst, Vec2 p, float aa, const Color& bone)
{
    Color ink = Hex(PAL_INK);
    float cranium = SdEllipse(p, Vec2{0, -0.2f}, Vec2{0.78f, 0.66f});
    float brow = SdEllipse(p, Vec2{0, -0.02f}, Vec2{0.92f, 0.26f});
    float cheeks = SdEllipse(p, Vec2{0, 0.22f}, Vec2{0.7f, 0.3f});
    float jaw = SdBox(p, Vec2{0, 0.52f}, Vec2{0.5f, 0.24f}, 0.0f, 0.16f);
    float skull = Min(Min(cranium, brow), Min(cheeks, jaw));
    dst = Over(dst, ink, Coverage(skull - 0.09f, aa));
    dst = Over(dst, bone, Coverage(skull, aa));
    // Shading at the top of the cranium, brow highlight.
    dst = Over(dst, Hex(0xFFFFFF, 0.25f), Coverage(SdEllipse(p, Vec2{-0.2f, -0.5f}, Vec2{0.3f, 0.16f}), aa * 4.0f));
    float eyeL = SdEllipse(p, Vec2{-0.34f, 0.1f}, Vec2{0.22f, 0.15f});
    float eyeR = SdEllipse(p, Vec2{0.34f, 0.1f}, Vec2{0.22f, 0.15f});
    float nose = Min(SdCircle(p, Vec2{-0.08f, 0.34f}, 0.065f), SdCircle(p, Vec2{0.08f, 0.34f}, 0.065f));
    dst = Over(dst, ink, Coverage(Min(Min(eyeL, eyeR), nose), aa));
    // Teeth: an ink line with gaps, and two fangs.
    float mouth = SdBox(p, Vec2{0, 0.56f}, Vec2{0.4f, 0.025f});
    float gaps = 1e9f;
    for (int i = -3; i <= 3; i++)
        gaps = Min(gaps, SdBox(p, Vec2{i * 0.11f, 0.56f}, Vec2{0.012f, 0.13f}));
    dst = Over(dst, ink, Coverage(Min(mouth, Max(gaps, jaw + 0.05f)), aa));
    Vec2 fangL[3] = {{-0.3f, 0.5f}, {-0.18f, 0.5f}, {-0.24f, 0.74f}};
    Vec2 fangR[3] = {{0.18f, 0.5f}, {0.3f, 0.5f}, {0.24f, 0.74f}};
    float fangs = Min(SdPolygon(p, fangL, 3), SdPolygon(p, fangR, 3));
    dst = Over(dst, ink, Coverage(fangs - 0.04f, aa));
    dst = Over(dst, bone, Coverage(fangs, aa));
    return dst;
}

Color PaintPirateInsignia(Color dst, Vec2 p, float aa, const Color& bone)
{
    // Two bananas crossed behind the skull like crossbones.
    constexpr float SCALE = 1.35f;
    for (int i = 0; i < 2; i++) {
        float ang = i == 0 ? 0.85f : -0.85f;
        float c = FastCos(ang);
        float s = FastSin(ang);
        Vec2 q = {(p.x * c + p.y * s) / SCALE, (-p.x * s + p.y * c) / SCALE + 0.12f};
        dst = PaintBanana(dst, q, aa / SCALE);
    }
    Vec2 sp = {p.x * 1.4f, p.y * 1.4f + 0.05f};
    return PaintGorillaSkull(dst, sp, aa * 1.4f, bone);
}

// --- Baboon face

Color PaintBaboonFace(Color dst, Vec2 p, float aa)
{
    Color ink = Hex(PAL_INK);
    Color fur = Hex(0x9C7A48);
    Color cheek = Hex(0xC9AC72);
    Color muzzle = Hex(0xD9927A);
    Color leather = Hex(0x6B4423);
    Color brass = Hex(PAL_BRASS);
    float head = SdEllipse(p, Vec2{0, -0.1f}, Vec2{0.62f, 0.62f});
    float cheeks = Min(SdEllipse(p, Vec2{-0.48f, 0.15f}, Vec2{0.34f, 0.36f}),
                         SdEllipse(p, Vec2{0.48f, 0.15f}, Vec2{0.34f, 0.36f}));
    float snout = SdEllipse(p, Vec2{0, 0.38f}, Vec2{0.3f, 0.5f});
    float all = Min(Min(head, cheeks), snout);
    dst = Over(dst, ink, Coverage(all - 0.08f, aa));
    dst = Over(dst, fur, Coverage(head, aa));
    dst = Over(dst, cheek, Coverage(cheeks, aa));
    dst = Over(dst, ink, Coverage(snout - 0.04f, aa));
    dst = Over(dst, muzzle, Coverage(snout, aa));
    dst = Over(dst, Hex(0xF0B8A0, 0.6f), Coverage(SdEllipse(p, Vec2{-0.08f, 0.3f}, Vec2{0.07f, 0.28f}), aa));
    float nostrils = Min(SdEllipse(p, Vec2{-0.1f, 0.74f}, Vec2{0.07f, 0.05f}),
                           SdEllipse(p, Vec2{0.1f, 0.74f}, Vec2{0.07f, 0.05f}));
    dst = Over(dst, Hex(0x4A2A26), Coverage(nostrils, aa));
    // Leather cap over the top of the head.
    float cap = Max(SdEllipse(p, Vec2{0, -0.2f}, Vec2{0.66f, 0.58f}), p.y + 0.22f);
    dst = Over(dst, ink, Coverage(cap - 0.06f, aa));
    dst = Over(dst, leather, Coverage(cap, aa));
    dst = Over(dst, Hex(0x8A5A30), Coverage(SdEllipse(p, Vec2{-0.2f, -0.55f}, Vec2{0.22f, 0.08f}), aa));
    // Goggles across the eyes: strap, brass rims, lenses with glints.
    dst = Over(dst, ink, Coverage(SdBox(p, Vec2{0, -0.12f}, Vec2{0.66f, 0.05f}), aa));
    for (int side = -1; side <= 1; side += 2) {
        Vec2 c = {side * 0.25f, -0.1f};
        dst = Over(dst, ink, Coverage(SdCircle(p, c, 0.22f), aa));
        dst = Over(dst, brass, Coverage(SdCircle(p, c, 0.18f), aa));
        dst = Over(dst, Hex(0x1E3A4A), Coverage(SdCircle(p, c, 0.12f), aa));
        dst = Over(dst, Hex(0xF5F2EA), Coverage(SdCircle(p, Vec2{c.x - 0.04f, c.y - 0.05f}, 0.04f), aa));
    }
    return dst;
}

// --- Roundel

Color PaintRoundel(Color dst, Vec2 p, float aa)
{
    float r = Sqrt(p.x * p.x + p.y * p.y);
    dst = Over(dst, Hex(PAL_INK), Coverage(r - 1.0f, aa));
    dst = Over(dst, Hex(PAL_BANANA), Coverage(r - 0.93f, aa));
    dst = Over(dst, Hex(PAL_INK), Coverage(r - 0.7f, aa));
    dst = Over(dst, Hex(PAL_CREAM), Coverage(r - 0.64f, aa));
    Vec2 q = {p.x * 1.6f, p.y * 1.6f + 0.12f};
    return PaintBanana(dst, q, aa * 1.6f);
}

// --- Machine markings

// The crest's shield outline (clockwise in y-down space is counter-clockwise in y-up: SdPolygon takes either).
static const Vec2 SHIELD[] = {{-0.80f, -0.90f}, {0.80f, -0.90f}, {0.80f, 0.10f},  {0.66f, 0.50f},
                              {0.38f, 0.80f},   {0.0f, 1.0f},    {-0.38f, 0.80f}, {-0.66f, 0.50f},
                              {-0.80f, 0.10f}};

Color PaintHeroCrest(Color dst, Vec2 p, float aa, const Color& bone, const Color& field, float& cover)
{
    cover = 0.0f;
    // Wings: four feathers each side, swept back and down, behind the shield.
    float wings = 1e9f;
    for (int side = -1; side <= 1; side += 2) {
        for (int i = 0; i < 4; i++) {
            float y0 = -0.62f + i * 0.26f;
            Vec2 a = {side * 0.7f, y0};
            Vec2 b = {side * (1.7f - i * 0.22f), y0 - 0.32f + i * 0.12f};
            wings = Min(wings, SdSegment(p, a, b) - (0.085f - i * 0.008f));
        }
    }
    float shield = SdPolygon(p, SHIELD, static_cast<int>(sizeof(SHIELD) / sizeof(SHIELD[0])));
    float wingCover = Coverage(wings, aa) * Clamp((shield + 0.02f) / aa, 0.0f, 1.0f);
    dst = Over(dst, bone, wingCover);
    float rim = Coverage(shield, aa);
    dst = Over(dst, bone, rim);
    dst = Over(dst, field, Coverage(shield + 0.09f, aa));
    // The baboon's head: mane, cranium, the long muzzle, dark eye sockets and nostrils.
    float mane = SdEllipse(p, Vec2{0, -0.18f}, Vec2{0.5f, 0.34f});
    float cranium = SdCircle(p, Vec2{0, -0.32f}, 0.27f);
    float muzzle = SdEllipse(p, Vec2{0, 0.22f}, Vec2{0.17f, 0.42f});
    float head = Min(Min(mane, cranium), muzzle);
    dst = Over(dst, bone, Coverage(head, aa));
    float maneCut = Max(SdEllipse(p, Vec2{0, -0.05f}, Vec2{0.36f, 0.2f}), -muzzle + 0.04f);
    dst = Over(dst, field, Coverage(Max(maneCut, -cranium - 0.02f), aa) * 0.85f);
    float eyes = Min(SdEllipse(p, Vec2{-0.12f, -0.2f}, Vec2{0.08f, 0.045f}),
                     SdEllipse(p, Vec2{0.12f, -0.2f}, Vec2{0.08f, 0.045f}));
    float nostrils = Min(SdCircle(p, Vec2{-0.06f, 0.56f}, 0.035f), SdCircle(p, Vec2{0.06f, 0.56f}, 0.035f));
    float brow = SdBox(p, Vec2{0, -0.29f}, Vec2{0.22f, 0.018f});
    dst = Over(dst, field, Coverage(Min(Min(eyes, nostrils), brow), aa));
    cover = Max(Max(wingCover, rim), Coverage(head, aa));
    return dst;
}

Color PaintPirateMark(Color dst, Vec2 p, float aa, const Color& paint, float& cover)
{
    // Rough brush edges: the distances wobble with noise.
    float wobble = (TileNoise(p.x * 2.3f + 3.1f, p.y * 2.3f) - 0.5f) * 0.16f;
    float bones = 1e9f;
    for (int i = 0; i < 2; i++) {
        float s = i == 0 ? 1.0f : -1.0f;
        Vec2 a = {-0.9f * s, -0.55f};
        Vec2 b = {0.9f * s, 0.85f};
        float shaft = SdSegment(p, a, b) - 0.085f;
        float knobs = Min(Min(SdCircle(p, Vec2{a.x - 0.06f, a.y + 0.08f * s}, 0.12f),
                              SdCircle(p, Vec2{a.x + 0.08f * s, a.y - 0.07f}, 0.12f)),
                          Min(SdCircle(p, Vec2{b.x + 0.06f * s, b.y - 0.08f}, 0.12f),
                              SdCircle(p, Vec2{b.x - 0.08f * s, b.y + 0.07f}, 0.12f)));
        bones = Min(bones, Min(shaft, knobs));
    }
    float cranium = SdEllipse(p, Vec2{0, -0.2f}, Vec2{0.5f, 0.42f});
    float brow = SdEllipse(p, Vec2{0, -0.05f}, Vec2{0.6f, 0.16f});
    float jaw = SdBox(p, Vec2{0, 0.28f}, Vec2{0.32f, 0.18f}, 0.0f, 0.08f);
    float skull = Min(Min(cranium, brow), jaw) + wobble;
    // Drips running down from the bottom of the jaw and the bones' ends.
    float drips = 1e9f;
    static const float DRIP_X[5] = {-0.22f, -0.05f, 0.16f, -0.86f, 0.9f};
    static const float DRIP_LEN[5] = {0.32f, 0.18f, 0.42f, 0.22f, 0.3f};
    static const float DRIP_TOP[5] = {0.4f, 0.4f, 0.4f, 0.9f, 0.9f};
    for (int i = 0; i < 5; i++) {
        Vec2 a = {DRIP_X[i], DRIP_TOP[i]};
        Vec2 b = {DRIP_X[i], DRIP_TOP[i] + DRIP_LEN[i]};
        drips = Min(drips, SdSegment(p, a, b) - 0.03f);
    }
    float shape = Min(Min(skull, bones + wobble), drips);
    // The face's holes (deep sockets under the brow, a nose slot, a grille of teeth) leave the paint under it.
    float sockets = Min(SdEllipse(p, Vec2{-0.2f, 0.03f}, Vec2{0.15f, 0.11f}),
                        SdEllipse(p, Vec2{0.2f, 0.03f}, Vec2{0.15f, 0.11f}));
    float nose = SdBox(p, Vec2{0, 0.17f}, Vec2{0.04f, 0.06f});
    float teeth = 1e9f;
    for (int i = -2; i <= 2; i++)
        teeth = Min(teeth, SdBox(p, Vec2{i * 0.11f, 0.34f}, Vec2{0.018f, 0.09f}));
    float holes = Min(Min(sockets, nose), teeth) + wobble * 0.5f;
    cover = Coverage(shape, aa) * (1.0f - Coverage(holes, aa));
    return Over(dst, paint, cover);
}

} // namespace content
