// The procedural portrait of Captain "Red" Baboon, painted at build time (docs/design.md §8). The sitter faces the
// viewer, so he is sculpted as a relief: every feature is a height over the picture plane (toward the viewer), from the
// jacket's shoulders to the end of the mandrill muzzle, which comes furthest forward. The relief is then lit like a
// sculpture: normals from the heights, a cool key from above the front, shadows cast across the relief, occlusion
// from how deep a point lies below its surroundings, a soft scattering in the skin, a glint in the eyes. Fur is
// painted over it in strokes (the mane, the cheeks' white whiskers, the golden beard, the collar's fleece), and the
// whole is graded: dark and desaturated, with the red of the nose, the scarf and the blue of the cheek ridges kept.
//
// The face: a heavy brow shelf pressing down over close-set, deep-set amber eyes; the long muzzle foreshortened toward
// the viewer, a red stripe down its middle to the red nose with its big nostrils, and on each side the swollen, deeply
// grooved blue-white cheek ridges; dark skin with folds around the eyes and the bridge; a low growl baring the long
// upper canines and the front teeth under the drawn-up lip; a white whisker fringe, a dark olive-grey mane, a golden
// beard under the chin. The costume: a leather flying helmet
// with ear flaps and brass goggles pushed up on it, the flight jacket's sheepskin collar, the red scarf knotted at the
// throat. Scars: across the brow and cheek, through the lip, a notch out of the ear.
#include "painting.h"

#include <math.h>
#include <stdio.h>

#include <algorithm>
#include <thread>

namespace portrait {

namespace {

// The relief is painted at twice the picture's size, then halved.
constexpr int PAINT = SIZE * 2;

// One relief unit is half the picture's width: x and y run -1..1 (y up), heights are in the same unit.
constexpr float PIXEL = 2.0f / PAINT;

// Below any feature.
constexpr float NOTHING = -10.0f;

// --- Small maths

float Smoothstep(float edge0, float edge1, float x)
{
    float t = Clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Polynomial smooth maximum: blends two heights over `k`.
float SmoothMax(float a, float b, float k)
{
    float h = Clamp(0.5f + 0.5f * (a - b) / k, 0.0f, 1.0f);
    return b + (a - b) * h + k * h * (1.0f - h);
}

uint32_t Hash(int x, int y, int z)
{
    uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u +
                 static_cast<uint32_t>(z) * 2147483647u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float HashFloat(int x, int y, int z)
{
    return static_cast<float>(Hash(x, y, z) & 0xFFFFFF) / 16777215.0f;
}

// Value noise in 2D (with a seed), smoothly interpolated, -1..1.
float Noise(float x, float y, int seed)
{
    float fx = floorf(x);
    float fy = floorf(y);
    int ix = static_cast<int>(fx);
    int iy = static_cast<int>(fy);
    float tx = x - fx;
    float ty = y - fy;
    tx = tx * tx * (3.0f - 2.0f * tx);
    ty = ty * ty * (3.0f - 2.0f * ty);
    float a = HashFloat(ix, iy, seed);
    float b = HashFloat(ix + 1, iy, seed);
    float c = HashFloat(ix, iy + 1, seed);
    float d = HashFloat(ix + 1, iy + 1, seed);
    return Lerp(Lerp(a, b, tx), Lerp(c, d, tx), ty) * 2.0f - 1.0f;
}

float Fbm(float x, float y, int seed, int octaves)
{
    float sum = 0.0f;
    float amplitude = 0.5f;
    for (int i = 0; i < octaves; i++) {
        sum += amplitude * Noise(x, y, seed + i * 17);
        x = x * 2.03f + 1.7f;
        y = y * 2.03f + 9.2f;
        amplitude *= 0.5f;
    }
    return sum;
}

// Thin lines where the noise crosses zero: creases and wrinkles.
float Ridges(float x, float y, int seed)
{
    return 1.0f - fabsf(Noise(x, y, seed));
}

// An ellipsoidal cap: `rise` above `base` at (cx, cy), falling to `base` at the ellipse's edge; NOTHING outside it.
float Cap(float x, float y, float cx, float cy, float rx, float ry, float base, float rise)
{
    float u = (x - cx) / rx;
    float v = (y - cy) / ry;
    float d = u * u + v * v;
    if (d >= 1.0f)
        return NOTHING;
    return base + rise * sqrtf(1.0f - d);
}

// Distance from (x, y) to the segment a-b, and how far along it (0..1) the nearest point is.
float SegmentDistance(float x, float y, Vec2 a, Vec2 b, float& along)
{
    float dx = b.x - a.x;
    float dy = b.y - a.y;
    along = Clamp(((x - a.x) * dx + (y - a.y) * dy) / (dx * dx + dy * dy), 0.0f, 1.0f);
    float px = a.x + dx * along - x;
    float py = a.y + dy * along - y;
    return sqrtf(px * px + py * py);
}

// --- What the relief is made of

enum Material : int {
    BACKGROUND,
    SKIN,      // the dark bare skin round the eyes, on the brow, the muzzle's sides and the lips
    RED,       // the nose stripe and the nose
    BLUE,      // the grooved cheek ridges
    NOSTRIL,
    EYE,
    MANE,      // dark olive-grey hair
    FRINGE,    // the white whiskers on the cheeks
    BEARD,     // the golden beard
    EAR,
    LEATHER,   // the flying helmet
    BRASS,     // the goggles' rims
    GLASS,
    STRAP,
    JACKET,
    FLEECE,    // the collar's sheepskin
    SCARF,
    TOOTH,     // yellowed ivory
    GUM,
    MOUTH,     // the dark between the teeth
    MATERIAL_COUNT
};

struct Relief {
    float height = NOTHING;
    int material = BACKGROUND;
    float groove = 0.0f;   // in a cheek ridge's groove (0..1), for its darker colour
    float iris = 0.0f;     // across the eye: 0 the white, 1 the iris, 2 the pupil
};

void Put(Relief& r, float height, int material)
{
    if (height > r.height) {
        r.height = height;
        r.material = material;
    }
}

// The eyes: centres and the almond's half width and half height; the brow's line over them.
constexpr float EYE_X = 0.125f;
constexpr float EYE_Y = 0.17f;
constexpr float EYE_HALF_WIDTH = 0.062f;
constexpr float EYE_HALF_HEIGHT = 0.026f;

// The growl: the upper lip's lower edge, drawn up and back highest over the canines, and the lower lip's top.
float UpperLipEdge(float x)
{
    float ax = fabsf(x);
    float overCanine = (ax - 0.095f) / 0.05f;
    return -0.532f + 0.042f * expf(-overCanine * overCanine) + 0.012f * expf(-(ax / 0.04f) * (ax / 0.04f));
}

float LowerLipTop(float x)
{
    return -0.583f - 0.012f * (x / 0.15f) * (x / 0.15f);
}

float BrowLine(float x)
{
    // Lower toward the middle: the brows pressed down in a glare.
    return 0.228f + 0.12f * fabsf(x) - 0.06f * x * x;
}

// The muzzle's height along it: it comes toward the viewer from between the eyes to the nose.
float MuzzleBase(float y)
{
    return 0.8f + 0.36f * Smoothstep(0.14f, -0.38f, y);
}

// The cheek ridges' axis, from beside the eyes down along the muzzle (for the right side; x mirrors).
constexpr Vec2 RIDGE_TOP = {0.075f, 0.06f};
constexpr Vec2 RIDGE_BOTTOM = {0.175f, -0.32f};

// The scars: across the brow and down the cheek on the viewer's right, and through the upper lip.
constexpr Vec2 SCAR_TOP = {0.04f, 0.37f};
constexpr Vec2 SCAR_BOTTOM = {0.36f, -0.08f};
constexpr Vec2 LIP_SCAR_TOP = {0.07f, -0.46f};
constexpr Vec2 LIP_SCAR_BOTTOM = {0.085f, -0.6f};

float ScarAmount(float x, float y)
{
    float along = 0.0f;
    float wobble = 0.004f * Noise(x * 60.0f, y * 60.0f, 91);
    float brow = SegmentDistance(x, y, SCAR_TOP, SCAR_BOTTOM, along) + wobble;
    float taper = Smoothstep(0.0f, 0.12f, along) * Smoothstep(1.0f, 0.85f, along);
    float a = (1.0f - Smoothstep(0.006f, 0.014f, brow)) * taper;
    float lip = SegmentDistance(x, y, LIP_SCAR_TOP, LIP_SCAR_BOTTOM, along) + wobble;
    float b = 1.0f - Smoothstep(0.004f, 0.01f, lip);
    return fmaxf(a, b);
}

// The face's skin: forehead, brow shelf, eye sockets, the muzzle's dark sides, the lips; with its folds.
float SkinHeight(float x, float y)
{
    float ax = fabsf(x);
    float h = Cap(x, y, 0.0f, 0.1f, 0.41f, 0.44f, 0.5f, 0.38f);
    // The brow shelf: a heavy ridge over both eyes, deepest pressed between them.
    float brow = BrowLine(x);
    float shelf = 0.22f * expf(-((y - brow) / 0.05f) * ((y - brow) / 0.05f)) * Smoothstep(0.4f, 0.28f, ax);
    h += shelf;
    // The eye sockets sink under it.
    float su = (ax - EYE_X) / 0.095f;
    float sv = (y - EYE_Y + 0.005f) / 0.06f;
    float socket = su * su + sv * sv;
    h -= 0.13f * Smoothstep(1.0f, 0.15f, socket);
    // The muzzle's dark sides, out from under the cheek ridges down to the lips.
    float sides = Cap(x, y, 0.0f, -0.3f, 0.28f, 0.33f, 0.72f, 0.34f);
    h = SmoothMax(h, sides, 0.06f);
    // The upper lip under the nose, the stern closed mouth, the lower lip.
    float upperLip = Cap(x, y, 0.0f, -0.47f, 0.18f, 0.075f, 0.98f, 0.13f);
    float lowerLip = Cap(x, y, 0.0f, -0.585f, 0.135f, 0.05f, 0.96f, 0.09f);
    h = SmoothMax(h, upperLip, 0.03f);
    h = SmoothMax(h, lowerLip, 0.02f);
    // The upper lip's edge curls up and out over the bared teeth.
    float curl = (y - UpperLipEdge(x) - 0.011f) / 0.011f;
    h += 0.02f * expf(-curl * curl) * Smoothstep(0.19f, 0.15f, ax);
    // Folds: furrows across the forehead and between the brows, rings of wrinkles under the eyes, creases over the
    // bridge and down from the nose to the mouth's corners; fine wrinkling everywhere.
    float forehead = Smoothstep(brow + 0.03f, brow + 0.06f, y) * Smoothstep(0.46f, 0.38f, y);
    h -= 0.007f * forehead * powf(Ridges(x * 9.0f, y * 70.0f, 3), 6.0f);
    float glabella = Smoothstep(0.05f, 0.0f, ax - 0.012f) * Smoothstep(0.12f, 0.2f, y) * Smoothstep(0.3f, 0.26f, y);
    h -= 0.012f * glabella * powf(fabsf(sinf(x * 160.0f)), 3.0f);
    float eyeDistance = sqrtf(su * su * 0.8f + sv * sv * 1.4f);
    float underEye = Smoothstep(0.7f, 1.0f, eyeDistance) * Smoothstep(1.9f, 1.4f, eyeDistance) *
                     Smoothstep(EYE_Y + 0.02f, EYE_Y - 0.01f, y);
    h -= 0.006f * underEye * powf(fabsf(sinf(eyeDistance * 22.0f + 2.0f * Noise(x * 20.0f, y * 20.0f, 5))), 4.0f);
    float fine = Ridges(x * 40.0f, y * 55.0f, 7) * Ridges(x * 23.0f, y * 31.0f, 8);
    h -= 0.006f * powf(fine, 4.0f);
    // Coarse folds over the muzzle's sides and round the mouth.
    float muzzleSides = Smoothstep(0.1f, -0.1f, y) * Smoothstep(-0.62f, -0.45f, y);
    h -= 0.012f * muzzleSides * powf(Ridges(x * 14.0f + 2.0f * Noise(x * 5.0f, y * 5.0f, 9), y * 6.0f, 10), 5.0f);
    return h;
}

// A tooth's outline: a rounded strip between `top` and `bottom` (bottom < top for an upper tooth, the other way for
// a lower one), `halfWidth` wide at its root, narrowing by `taper` (0 square, 1 to a point) toward its tip. Returns
// how far across it the point is (0 middle, 1 edge), or a negative value outside.
float ToothAcross(float x, float y, float centre, float top, float bottom, float halfWidth, float taper)
{
    float t = (y - top) / (bottom - top);
    if (t < 0.0f || t > 1.0f)
        return -1.0f;
    float width = halfWidth * (1.0f - taper * t * t) * (t > 0.85f ? sqrtf(fmaxf(0.0f, (1.0f - t) / 0.15f)) : 1.0f);
    if (width <= 0.0f)
        return -1.0f;
    float across = fabsf(x - centre) / width;
    return across <= 1.0f ? across : -1.0f;
}

// The low growl: the jaws barely apart, the upper lip drawn up and back off the gum line, the long upper canines and
// the front teeth bared, the lower teeth showing between them; everything set back under the lips.
void Growl(Relief& r, float x, float y)
{
    float ax = fabsf(x);
    float edge = UpperLipEdge(x);
    float lower = LowerLipTop(x);
    if (ax > 0.18f || y > edge || y < lower - 0.04f)
        return;
    // Just behind the lips' surface, so the lip shades the teeth without burying them.
    const float BASE = SkinHeight(x, edge + 0.02f) - 0.03f;
    bool opening = y > lower;
    if (opening) {
        r.height = BASE - 0.04f;
        r.material = MOUTH;
    }
    // The gum line just under the lifted lip.
    if (opening && y > edge - 0.016f) {
        r.height = BASE + 0.006f;
        r.material = GUM;
    }
    auto tooth = [&](float across, int index, float lift) {
        if (across < 0.0f)
            return;
        float height = BASE + lift + 0.014f * sqrtf(1.0f - across * across);
        if (height > r.height || r.material == MOUTH || r.material == GUM) {
            r.height = height;
            r.material = TOOTH;
            r.groove = across;
            r.iris = static_cast<float>(index);
        }
    };
    // Upper incisors, a little uneven; premolars behind the canines.
    constexpr float INCISORS[4] = {-0.058f, -0.02f, 0.02f, 0.058f};
    constexpr float INCISOR_LENGTH[4] = {0.036f, 0.044f, 0.042f, 0.034f};
    for (int i = 0; i < 4; i++) {
        float top = UpperLipEdge(INCISORS[i]) - 0.014f;
        tooth(ToothAcross(x, y, INCISORS[i], top, top - INCISOR_LENGTH[i], 0.0175f, 0.25f), i, 0.0f);
    }
    for (float s = -1.0f; s <= 1.0f; s += 2.0f) {
        for (int i = 0; i < 2; i++) {
            float centre = s * (0.132f + 0.024f * static_cast<float>(i));
            float top = UpperLipEdge(centre) - 0.012f;
            tooth(ToothAcross(x, y, centre, top, top - 0.028f, 0.012f, 0.3f), 10 + i, -0.008f);
        }
        // The long upper canine, curving a little outward, its point over the lower lip.
        float centre = s * (0.095f + 0.008f * Smoothstep(-0.5f, -0.6f, y));
        float top = UpperLipEdge(s * 0.095f) - 0.01f;
        tooth(ToothAcross(x, y, centre, top, -0.618f, 0.017f, 0.92f), 4, 0.006f);
        // The lower canine and incisors rising from behind the lower lip.
        tooth(ToothAcross(x, y, s * 0.072f, lower, lower + 0.034f, 0.012f, 0.9f), 5, -0.012f);
        for (int i = 0; i < 2; i++) {
            float c = s * (0.016f + 0.03f * static_cast<float>(i));
            tooth(ToothAcross(x, y, c, lower, lower + 0.016f, 0.013f, 0.2f), 6 + i, -0.016f);
        }
    }
}

Relief Sculpt(float x, float y)
{
    Relief r;
    float ax = fabsf(x);
    float side = x < 0.0f ? -1.0f : 1.0f;

    // The flight jacket's shoulders, creased leather.
    float shoulder = Cap(x, y, side * 0.78f, -1.3f, 0.78f, 0.62f, 0.0f, 0.5f);
    float jacket = fmaxf(shoulder, Cap(x, y, 0.0f, -1.5f, 0.7f, 0.5f, 0.0f, 0.55f));
    if (jacket > NOTHING)
        jacket += 0.02f * powf(Ridges(x * 3.0f + y, y * 5.0f, 21), 6.0f) + 0.002f * Fbm(x * 60.0f, y * 60.0f, 22, 2);
    Put(r, jacket, JACKET);

    // The mane: the head's hair and the long hair falling to the shoulders round the face.
    float headHair = Cap(x, y, 0.0f, 0.06f, 0.7f, 0.86f, 0.22f, 0.42f);
    float mane = fmaxf(headHair, Cap(x, y, 0.0f, -0.42f, 0.8f, 0.6f, 0.22f, 0.34f));
    if (mane > NOTHING)
        mane += 0.02f * Fbm(x * 12.0f, y * 6.0f, 31, 3);
    Put(r, mane, MANE);

    // The sheepskin collar standing round the neck, and the scarf knotted at the throat in front of it.
    for (float s = -1.0f; s <= 1.0f; s += 2.0f) {
        float collar = Cap(x, y, s * 0.44f, -0.92f, 0.36f, 0.22f, 0.36f, 0.36f);
        if (collar > NOTHING)
            collar += 0.02f * fabsf(Fbm(x * 40.0f, y * 40.0f, 41, 3));
        Put(r, collar, FLEECE);
    }
    float band = Cap(x, y, 0.0f, -0.87f, 0.46f, 0.075f, 0.66f, 0.1f);
    float knot = Cap(x, y, 0.04f, -0.96f, 0.19f, 0.12f, 0.72f, 0.14f);
    float tail = Cap(x, y, 0.13f, -1.12f, 0.12f, 0.2f, 0.66f, 0.08f);
    float scarf = fmaxf(fmaxf(band, knot), tail);
    if (scarf > NOTHING)
        scarf += 0.012f * sinf(x * 40.0f + y * 25.0f + 2.0f * Noise(x * 8.0f, y * 8.0f, 42));
    Put(r, scarf, SCARF);

    // The beard under the chin, golden.
    float beard = Cap(x, y, 0.0f, -0.73f, 0.33f, 0.25f, 0.56f, 0.34f);
    if (beard > NOTHING)
        beard += 0.015f * Fbm(x * 20.0f, y * 8.0f, 51, 3);
    Put(r, beard, BEARD);

    // The ear on the viewer's left, under the helmet's flap, with a notch torn from its rim.
    float ear = Cap(x, y, -0.63f, -0.12f, 0.07f, 0.105f, 0.46f, 0.08f);
    float nx = (x + 0.685f) / 0.028f;
    float ny = (y + 0.07f) / 0.028f;
    if (nx * nx + ny * ny < 1.0f)
        ear = NOTHING;
    Put(r, ear, EAR);

    // The leather flying helmet hugging the skull, cut over the brow, with ear flaps; its seam and stitched binding.
    float rim = 0.415f - 0.42f * x * x;
    float helmet = y > rim ? Cap(x, y, 0.0f, 0.3f, 0.58f, 0.56f, 0.42f, 0.42f) : NOTHING;
    if (helmet > NOTHING) {
        helmet += 0.012f * Smoothstep(0.03f, 0.0f, y - rim);
        helmet -= 0.006f * Smoothstep(0.012f, 0.0f, ax);
        helmet += 0.006f * powf(Ridges(x * 6.0f, y * 9.0f, 61), 6.0f) + 0.0015f * Noise(x * 160.0f, y * 160.0f, 62);
        // Side panels' seams curving down to the flaps.
        float seam = fabsf(ax - 0.33f - 0.15f * (y - 0.3f) * (y - 0.3f));
        helmet -= 0.006f * Smoothstep(0.01f, 0.0f, seam);
    }
    Put(r, helmet, LEATHER);
    float flap = Cap(x, y, side * 0.58f, 0.12f, 0.08f, 0.22f, 0.4f, 0.06f);
    Put(r, flap, LEATHER);

    // The goggles pushed up on the helmet: their strap across it, brass rims, glass.
    if (helmet > NOTHING && fabsf(y - 0.565f) < 0.032f)
        Put(r, helmet + 0.012f, STRAP);
    for (float s = -1.0f; s <= 1.0f; s += 2.0f) {
        float gx = x - s * 0.19f;
        float gy = y - 0.565f;
        float d = sqrtf(gx * gx + gy * gy);
        if (helmet > NOTHING && d < 0.125f) {
            float ring = 0.05f * sqrtf(fmaxf(0.0f, 1.0f - ((d - 0.105f) / 0.022f) * ((d - 0.105f) / 0.022f)));
            // The glass sits flat, at the height of the helmet under the lens's centre.
            float lens = Cap(s * 0.19f, 0.565f, 0.0f, 0.3f, 0.58f, 0.56f, 0.42f, 0.42f);
            if (d > 0.083f)
                Put(r, helmet + 0.035f + ring, BRASS);
            else
                Put(r, lens + 0.045f - 0.01f * d / 0.083f, GLASS);
        }
    }
    float bridge = helmet > NOTHING && ax < 0.08f && fabsf(y - 0.565f) < 0.01f ? helmet + 0.04f : NOTHING;
    Put(r, bridge, BRASS);

    // The face's skin.
    float skin = SkinHeight(x, y);
    if (y > rim - 0.01f && skin > NOTHING)
        skin = fminf(skin, helmet - 0.02f);
    Put(r, skin, SKIN);

    // The eyes in their sockets: almonds, their outer corners a little higher.
    float eu = (ax - EYE_X) / EYE_HALF_WIDTH;
    float ev = (y - EYE_Y - 0.25f * EYE_HALF_HEIGHT * eu) / EYE_HALF_HEIGHT;
    float lid = powf(fmaxf(0.0f, 1.0f - eu * eu), 0.75f);
    if (fabsf(eu) < 1.0f && fabsf(ev) < lid) {
        float ball = SkinHeight(x, y) + 0.004f + 0.012f * sqrtf(fmaxf(0.0f, 1.0f - eu * eu - ev * ev * 0.3f));
        r.height = ball;
        r.material = EYE;
        // The eyes glare at the viewer: the iris fills most of the opening.
        float iris = sqrtf((eu * 0.95f) * (eu * 0.95f) * 2.4f + (ev * 0.5f) * (ev * 0.5f));
        r.iris = iris < 0.55f ? (iris < 0.24f ? 2.0f : 1.0f) : 0.0f;
    }

    // The cheek ridges: swollen lobes down each side of the muzzle, deeply grooved along their length.
    float along = 0.0f;
    Vec2 top = {side * RIDGE_TOP.x, RIDGE_TOP.y};
    Vec2 bottom = {side * RIDGE_BOTTOM.x, RIDGE_BOTTOM.y};
    float d = SegmentDistance(x, y, top, bottom, along);
    float halfWidth = 0.035f + 0.085f * powf(sinf(PI * Clamp(along * 0.92f + 0.05f, 0.0f, 1.0f)), 0.6f);
    if (d < halfWidth) {
        float across = d / halfWidth;
        // Which side of the axis: the grooves run along the lobe at fixed fractions of its width.
        float dx = bottom.x - top.x;
        float dy = bottom.y - top.y;
        float sign = ((x - top.x) * dy - (y - top.y) * dx) * side > 0.0f ? 1.0f : -1.0f;
        float position = sign * across;
        float wave = 0.5f + 0.5f * cosf((position + 1.0f) * PI * 4.5f + 0.5f * Noise(x * 25.0f, y * 25.0f, 81));
        float grooves = powf(wave, 0.45f);
        float lobe = MuzzleBase(y) - 0.05f + 0.07f * sqrtf(1.0f - across * across);
        lobe -= 0.03f * (1.0f - grooves) * Smoothstep(1.0f, 0.7f, across);
        lobe += 0.003f * Fbm(x * 60.0f, y * 60.0f, 82, 3);
        lobe -= 0.006f * powf(fabsf(sinf(y * 80.0f + 2.0f * Noise(x * 10.0f, y * 5.0f, 83))), 5.0f) *
                Smoothstep(-0.34f, -0.2f, y);
        if (lobe > r.height - 0.02f) {
            r.height = SmoothMax(lobe, r.height, 0.015f);
            r.material = BLUE;
            r.groove = (1.0f - grooves) * Smoothstep(1.0f, 0.8f, across);
        }
    }

    // The white whisker fringe on the cheeks, outside the ridges.
    float outside = d - halfWidth;
    if (r.material == SKIN && outside > 0.0f && outside < 0.075f && y < 0.07f && y > -0.5f)
        r.material = FRINGE;

    // The red stripe down the middle of the muzzle, widening to the nose.
    float stripeT = Clamp((0.14f - y) / 0.5f, 0.0f, 1.0f);
    float stripeWidth = Lerp(0.035f, 0.082f, stripeT);
    if (ax < stripeWidth && y < 0.15f && y > -0.36f) {
        float stripe = MuzzleBase(y) + 0.028f * sqrtf(1.0f - (ax / stripeWidth) * (ax / stripeWidth));
        stripe -= 0.006f * powf(Ridges(x * 30.0f, y * 90.0f, 71), 6.0f) * Smoothstep(0.0f, 0.1f, y);
        // The snarl wrinkles the muzzle upward: folds across the stripe above the nose.
        float snarlFolds = powf(fabsf(sinf(y * 95.0f + 3.0f * Noise(x * 12.0f, y * 4.0f, 72))), 4.0f);
        stripe -= 0.009f * snarlFolds * Smoothstep(-0.32f, -0.2f, y) * Smoothstep(0.02f, -0.1f, y);
        if (stripe > r.height - 0.03f) {
            r.height = SmoothMax(stripe, r.height, 0.02f);
            r.material = RED;
        }
    }

    // The nose: red, broad, its big nostrils facing forward and down.
    // Each half of the nose pad is its own swelling round its nostril, with a groove down the middle between them.
    float nose = NOTHING;
    for (float s = -1.0f; s <= 1.0f; s += 2.0f)
        nose = fmaxf(nose, Cap(x, y, s * 0.05f, -0.37f, 0.072f, 0.06f, MuzzleBase(-0.37f) - 0.03f, 0.075f));
    nose -= 0.012f * Smoothstep(0.012f, 0.0f, ax);
    if (nose > r.height - 0.02f && nose > NOTHING) {
        r.height = SmoothMax(nose, r.height, 0.02f);
        r.material = RED;
        // The nostrils: large, slanting down and out, opening forward and down.
        float tx = ax - 0.052f;
        float ty = y + 0.385f;
        float ux = (tx * 0.85f + ty * 0.53f) / 0.024f;
        float uy = (-tx * 0.53f + ty * 0.85f) / 0.016f;
        float nostril = ux * ux + uy * uy;
        if (nostril < 1.0f) {
            r.height -= 0.05f * (1.0f - nostril);
            r.material = NOSTRIL;
        }
    }
    Growl(r, x, y);

    // Skin is never smooth: a fine, uneven relief of pores and creases over all of it.
    if (r.material == SKIN || r.material == RED || r.material == BLUE || r.material == EAR) {
        float grain = Fbm(x * 90.0f, y * 90.0f, 141, 3);
        float creases = powf(Ridges(x * 35.0f + Noise(x * 8.0f, y * 8.0f, 142), y * 50.0f, 143), 8.0f);
        r.height += 0.0025f * grain - 0.004f * creases;
    }
    return r;
}

// --- The painted layers

std::vector<Relief> relief(static_cast<size_t>(PAINT) * PAINT);
std::vector<float> heights(static_cast<size_t>(PAINT) * PAINT);
std::vector<float> occlusion(static_cast<size_t>(PAINT) * PAINT);
std::vector<float> lit(static_cast<size_t>(PAINT) * PAINT);      // how much key light reaches each point
std::vector<Vec3> canvas(static_cast<size_t>(PAINT) * PAINT);
std::vector<float> coverage(static_cast<size_t>(PAINT) * PAINT);

float X(int px)
{
    return (static_cast<float>(px) + 0.5f) * PIXEL - 1.0f;
}

float Y(int py)
{
    return 1.0f - (static_cast<float>(py) + 0.5f) * PIXEL;
}

float HeightAt(int px, int py)
{
    px = std::clamp(px, 0, PAINT - 1);
    py = std::clamp(py, 0, PAINT - 1);
    return heights[static_cast<size_t>(py) * PAINT + px];
}

template <typename RowFunction>
void ForEachRow(RowFunction function)
{
    int threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; t++) {
        pool.emplace_back([t, threads, &function] {
            for (int y = t; y < PAINT; y += threads)
                function(y);
        });
    }
    for (std::thread& thread : pool)
        thread.join();
}

// The key light: cool, from above the front and a little to the left. A faint rim from behind, a dim fill.
const Vec3 KEY = Normalize(Vec3(-0.3f, 0.55f, 0.78f));
const Vec3 KEY_COLOR(1.55f, 1.58f, 1.68f);
const Vec3 FILL_COLOR(0.02f, 0.022f, 0.03f);
const Vec3 RIM_COLOR(0.18f, 0.2f, 0.26f);

Vec3 NormalAt(int px, int py)
{
    float dx = (HeightAt(px + 1, py) - HeightAt(px - 1, py)) / (2.0f * PIXEL);
    float dy = (HeightAt(px, py - 1) - HeightAt(px, py + 1)) / (2.0f * PIXEL);
    // Steep jumps between layers (the edge of a cap over the background) are clamped so they shade as a rounded edge.
    dx = Clamp(dx, -6.0f, 6.0f);
    dy = Clamp(dy, -6.0f, 6.0f);
    return Normalize(Vec3(-dx, -dy, 1.0f));
}

// How much of the key light reaches a point: marches toward the light over the relief.
float Shadow(int px, int py)
{
    float h = HeightAt(px, py);
    float planar = sqrtf(KEY.x * KEY.x + KEY.y * KEY.y);
    float stepX = KEY.x / planar;
    float stepY = KEY.y / planar;
    float rise = KEY.z / planar;
    float light = 1.0f;
    for (int i = 1; i < 160; i++) {
        float t = static_cast<float>(i) * 1.5f;
        float sx = static_cast<float>(px) + stepX * t;
        float sy = static_cast<float>(py) - stepY * t;
        float ray = h + rise * t * PIXEL;
        float above = HeightAt(static_cast<int>(sx), static_cast<int>(sy)) - ray;
        if (above > 0.0f)
            light = fminf(light, Clamp(1.0f - above / 0.01f, 0.0f, 1.0f));
        if (light <= 0.0f)
            return 0.0f;
    }
    return light;
}

// Box blur of the heights (separable, `radius` pixels), for the occlusion.
std::vector<float> Blurred(const std::vector<float>& source, int radius)
{
    std::vector<float> across(source.size());
    std::vector<float> out(source.size());
    for (int y = 0; y < PAINT; y++) {
        float sum = 0.0f;
        for (int x = -radius; x <= radius; x++)
            sum += source[static_cast<size_t>(y) * PAINT + std::clamp(x, 0, PAINT - 1)];
        for (int x = 0; x < PAINT; x++) {
            across[static_cast<size_t>(y) * PAINT + x] = sum / static_cast<float>(2 * radius + 1);
            sum += source[static_cast<size_t>(y) * PAINT + std::min(x + radius + 1, PAINT - 1)];
            sum -= source[static_cast<size_t>(y) * PAINT + std::max(x - radius, 0)];
        }
    }
    for (int x = 0; x < PAINT; x++) {
        float sum = 0.0f;
        for (int y = -radius; y <= radius; y++)
            sum += across[static_cast<size_t>(std::clamp(y, 0, PAINT - 1)) * PAINT + x];
        for (int y = 0; y < PAINT; y++) {
            out[static_cast<size_t>(y) * PAINT + x] = sum / static_cast<float>(2 * radius + 1);
            sum += across[static_cast<size_t>(std::min(y + radius + 1, PAINT - 1)) * PAINT + x];
            sum -= across[static_cast<size_t>(std::max(y - radius, 0)) * PAINT + x];
        }
    }
    return out;
}

void ComputeOcclusion()
{
    // The background counts as far behind, so outlines darken toward it.
    std::vector<float> clipped(heights.size());
    for (size_t i = 0; i < heights.size(); i++)
        clipped[i] = fmaxf(heights[i], -0.2f);
    std::vector<float> near = Blurred(clipped, 6);
    std::vector<float> middle = Blurred(clipped, 18);
    std::vector<float> far = Blurred(clipped, 48);
    for (size_t i = 0; i < heights.size(); i++) {
        float h = clipped[i];
        float depth = fmaxf(0.0f, near[i] - h) * 9.0f + fmaxf(0.0f, middle[i] - h) * 3.5f +
                      fmaxf(0.0f, far[i] - h) * 1.2f;
        occlusion[i] = Clamp(1.0f - depth, 0.15f, 1.0f);
    }
}

// --- Materials

struct Look {
    Vec3 albedo;
    float specular;
    float shininess;
    float scatter;   // skin: light bleeding red into the shadow side
    float saturation;
};

Vec3 Grey(float v)
{
    return Vec3(v, v, v);
}

Look Describe(const Relief& r, float x, float y)
{
    Look look = {Grey(0.2f), 0.0f, 16.0f, 0.0f, 0.4f};
    float mottle = Fbm(x * 18.0f, y * 18.0f, 101, 4);
    float pores = Ridges(x * 120.0f, y * 120.0f, 102) * Ridges(x * 70.0f, y * 90.0f, 103);
    switch (r.material) {
    case SKIN:
        look.albedo = Vec3(0.11f, 0.095f, 0.11f) * (1.0f + 0.35f * mottle) * (0.85f + 0.3f * pores);
        look.specular = 0.2f;
        look.shininess = 26.0f;
        look.scatter = 0.5f;
        break;
    case RED:
        look.albedo = Vec3(0.44f, 0.045f, 0.065f) * (1.0f + 0.5f * mottle) * (0.85f + 0.3f * pores);
        look.specular = 0.4f * (0.6f + 0.8f * pores);
        look.shininess = 34.0f;
        look.scatter = 0.8f;
        look.saturation = 0.9f;
        break;
    case BLUE:
        look.albedo = Lerp(Vec3(0.3f, 0.34f, 0.46f), Vec3(0.13f, 0.12f, 0.24f), Clamp(r.groove, 0.0f, 1.0f) * 0.75f);
        look.albedo = look.albedo * (1.0f + 0.45f * mottle) * (0.85f + 0.3f * pores);
        look.specular = 0.35f;
        look.shininess = 30.0f;
        look.scatter = 0.4f;
        look.saturation = 0.6f;
        break;
    case NOSTRIL:
        look.albedo = Vec3(0.05f, 0.01f, 0.015f);
        look.saturation = 1.0f;
        break;
    case EYE:
        if (r.iris >= 2.0f)
            look.albedo = Grey(0.01f);
        else if (r.iris >= 1.0f)
            look.albedo = Vec3(0.85f, 0.5f, 0.12f) * (0.8f + 0.3f * mottle);
        else
            look.albedo = Vec3(0.12f, 0.09f, 0.06f);
        look.specular = 1.2f;
        look.shininess = 180.0f;
        look.saturation = 0.9f;
        break;
    case MANE:
        look.albedo = Vec3(0.1f, 0.105f, 0.085f) * (1.0f + 0.3f * mottle);
        look.saturation = 0.6f;
        break;
    case FRINGE:
        look.albedo = Vec3(0.68f, 0.68f, 0.64f) * (1.0f + 0.15f * mottle);
        break;
    case BEARD:
        look.albedo = Vec3(0.72f, 0.52f, 0.16f) * (1.0f + 0.2f * mottle);
        look.saturation = 0.75f;
        break;
    case EAR:
        look.albedo = Vec3(0.12f, 0.1f, 0.11f);
        look.scatter = 0.6f;
        look.specular = 0.2f;
        break;
    case LEATHER: {
        float scuff = Smoothstep(0.15f, 0.55f, Fbm(x * 9.0f, y * 9.0f, 111, 4));
        look.albedo = Lerp(Vec3(0.15f, 0.095f, 0.06f), Vec3(0.3f, 0.23f, 0.17f), scuff * 0.5f);
        look.saturation = 0.6f;
        look.specular = 0.35f * (1.0f - scuff);
        look.shininess = 14.0f;
        break;
    }
    case STRAP:
        look.albedo = Vec3(0.1f, 0.09f, 0.08f);
        look.specular = 0.1f;
        break;
    case BRASS:
        look.albedo = Lerp(Vec3(0.55f, 0.42f, 0.2f), Vec3(0.22f, 0.18f, 0.1f), Smoothstep(-0.1f, 0.4f, mottle));
        look.specular = 1.4f;
        look.shininess = 50.0f;
        look.saturation = 0.7f;
        break;
    case GLASS:
        look.albedo = Vec3(0.03f, 0.035f, 0.04f);
        look.specular = 2.4f;
        look.shininess = 240.0f;
        break;
    case JACKET: {
        float scuff = Smoothstep(0.2f, 0.6f, Fbm(x * 6.0f, y * 6.0f, 121, 4));
        look.albedo = Lerp(Vec3(0.23f, 0.14f, 0.085f), Vec3(0.36f, 0.27f, 0.19f), scuff * 0.5f);
        look.specular = 0.4f * (1.0f - scuff);
        look.saturation = 0.7f;
        look.shininess = 12.0f;
        break;
    }
    case FLEECE:
        look.albedo = Vec3(0.56f, 0.5f, 0.4f) * (1.0f + 0.2f * mottle);
        break;
    case TOOTH: {
        // Yellowed ivory, stained toward the gum and between the teeth, wet; each tooth a little different.
        float stain = Smoothstep(UpperLipEdge(x) - 0.035f, UpperLipEdge(x) - 0.005f, y);
        float shade = 0.85f + 0.15f * HashFloat(static_cast<int>(r.iris), 3, 9);
        look.albedo = Lerp(Vec3(0.66f, 0.57f, 0.4f), Vec3(0.4f, 0.3f, 0.16f), stain * 0.8f) * shade;
        look.albedo = look.albedo * (1.0f - 0.45f * Smoothstep(0.7f, 1.0f, r.groove));
        look.specular = 0.9f;
        look.shininess = 70.0f;
        look.saturation = 0.7f;
        break;
    }
    case GUM:
        look.albedo = Vec3(0.32f, 0.12f, 0.14f) * (0.8f + 0.4f * mottle);
        look.specular = 0.6f;
        look.shininess = 50.0f;
        look.saturation = 0.7f;
        break;
    case MOUTH:
        look.albedo = Vec3(0.03f, 0.01f, 0.012f);
        break;
    case SCARF:
        look.albedo = Vec3(0.5f, 0.045f, 0.04f) * (0.85f + 0.3f * mottle);
        look.scatter = 0.2f;
        look.saturation = 1.0f;
        break;
    default:
        break;
    }
    float scar = r.material == SKIN || r.material == BLUE || r.material == RED || r.material == FRINGE ||
                         r.material == MANE ? ScarAmount(x, y) : 0.0f;
    if (scar > 0.0f) {
        look.albedo = Lerp(look.albedo, Vec3(0.52f, 0.44f, 0.43f), scar * 0.9f);
        look.saturation = Lerp(look.saturation, 0.4f, scar);
    }
    return look;
}

const Vec3 MATERIAL_COLORS[MATERIAL_COUNT] = {
    Grey(0.0f),           Vec3(0.3f, 0.2f, 0.35f), Vec3(0.9f, 0.1f, 0.1f),  Vec3(0.3f, 0.5f, 0.9f),
    Grey(0.05f),          Vec3(0.9f, 0.6f, 0.1f),  Vec3(0.2f, 0.35f, 0.2f), Grey(0.9f),
    Vec3(0.9f, 0.7f, 0.2f), Vec3(0.5f, 0.3f, 0.5f), Vec3(0.5f, 0.3f, 0.15f), Vec3(0.8f, 0.7f, 0.2f),
    Vec3(0.2f, 0.5f, 0.6f), Grey(0.3f),            Vec3(0.4f, 0.25f, 0.1f), Vec3(0.9f, 0.85f, 0.7f),
    Vec3(0.7f, 0.0f, 0.0f),  Vec3(0.95f, 0.9f, 0.7f), Vec3(0.8f, 0.4f, 0.5f), Grey(0.02f)};

Vec3 Shade(int px, int py, PaintMode mode)
{
    const Relief& r = relief[static_cast<size_t>(py) * PAINT + px];
    float x = X(px);
    float y = Y(py);
    if (r.material == BACKGROUND) {
        float glow = expf(-((x + 0.1f) * (x + 0.1f) * 1.4f + (y - 0.4f) * (y - 0.4f) * 1.2f));
        float smoke = 0.7f + 0.3f * Fbm(x * 3.0f, y * 3.0f, 5, 4);
        return Vec3(0.012f, 0.013f, 0.016f) + Vec3(0.05f, 0.055f, 0.065f) * glow * smoke;
    }
    if (mode == PaintMode::MATERIALS)
        return MATERIAL_COLORS[r.material] * 0.5f;
    Vec3 n = NormalAt(px, py);
    Look look = Describe(r, x, y);
    if (mode == PaintMode::CLAY)
        look = {Grey(0.5f), 0.2f, 20.0f, 0.0f, 0.0f};
    float ao = occlusion[static_cast<size_t>(py) * PAINT + px];
    float shadow = lit[static_cast<size_t>(py) * PAINT + px];
    Vec3 v(0.0f, 0.0f, 1.0f);
    float wrap = 0.15f + 0.25f * look.scatter;
    // The key is a spot on the face: it falls off toward the shoulders and the helmet's crown.
    float spot = Lerp(0.3f, 1.0f, expf(-((x + 0.03f) * (x + 0.03f) * 2.2f + (y - 0.02f) * (y - 0.02f) * 2.6f)));
    float diffuse = Clamp((Dot(n, KEY) + wrap) / (1.0f + wrap), 0.0f, 1.0f) * shadow * spot;
    Vec3 halfway = Normalize(KEY + v);
    float highlight = powf(fmaxf(0.0f, Dot(n, halfway)), look.shininess);
    float specular = look.specular * highlight * (look.shininess + 8.0f) / 60.0f;
    float rim = powf(1.0f - Clamp(n.z, 0.0f, 1.0f), 3.0f) * 0.6f;
    Vec3 color = Mul(look.albedo, KEY_COLOR * diffuse + FILL_COLOR * (0.5f + 0.5f * ao) + RIM_COLOR * rim) * ao;
    // Light scattered under the skin: a warm red glow where the key light fades out.
    float terminator = Smoothstep(0.0f, 0.35f, diffuse) * (1.0f - Smoothstep(0.35f, 0.8f, diffuse));
    color += Mul(look.albedo, Vec3(0.5f, 0.12f, 0.08f)) * (look.scatter * terminator * ao);
    color += KEY_COLOR * (specular * shadow * ao * spot);
    if (r.material == EYE) {
        // The catch-light: a hard little glint of the key in each eye.
        float glint = powf(fmaxf(0.0f, Dot(n, Normalize(KEY + v * 1.6f))), 600.0f);
        color += Grey(2.5f) * glint;
        // The iris holds a little light even in the brow's shadow (the painter's licence that makes eyes glare).
        if (r.iris >= 1.0f && r.iris < 2.0f)
            color += look.albedo * 0.16f;
    }
    if (r.material == TOOTH)
        color += look.albedo * 0.07f * ao;
    return color;
}

// --- Fur strokes

bool Furry(int material)
{
    return material == MANE || material == FRINGE || material == BEARD || material == FLEECE;
}

// Which way the hair lies on screen at a point (y down in pixels).
Vec2 HairFlow(int material, float x, float y, uint32_t seed)
{
    float wobble = 0.5f * Noise(x * 7.0f, y * 7.0f, 131);
    Vec2 flow = {0.0f, 1.0f};
    switch (material) {
    case MANE: {
        // Away from the face and down, the head's hair swept back over the helmet's edge.
        float dx = x;
        float dy = y - 0.1f;
        float length = sqrtf(dx * dx + dy * dy) + 1e-4f;
        flow = {dx / length * 0.8f, -dy / length * 0.6f + 0.7f};
        break;
    }
    case FRINGE:
        flow = {x < 0.0f ? -1.0f : 1.0f, 0.55f};
        break;
    case BEARD:
        flow = {-0.3f * x, 1.0f};
        break;
    case FLEECE: {
        float angle = static_cast<float>(seed % 6283u) * 0.001f;
        flow = {cosf(angle), sinf(angle)};
        break;
    }
    default:
        break;
    }
    float c = cosf(wobble);
    float s = sinf(wobble);
    Vec2 turned = {flow.x * c - flow.y * s, flow.x * s + flow.y * c};
    float length = sqrtf(turned.x * turned.x + turned.y * turned.y) + 1e-5f;
    return {turned.x / length, turned.y / length};
}

struct Stroke {
    Vec2 from;
    Vec2 to;
    float bend;
    float width;
    Vec3 color;
    Vec3 tipColor;
    float opacity;
    float height;
};

void PaintStroke(const Stroke& s)
{
    Vec2 d = {s.to.x - s.from.x, s.to.y - s.from.y};
    float length = sqrtf(d.x * d.x + d.y * d.y);
    if (length < 0.5f)
        return;
    Vec2 axis = {d.x / length, d.y / length};
    Vec2 normal = {-axis.y, axis.x};
    float margin = s.width + fabsf(s.bend) + 2.0f;
    int x0 = std::max(0, static_cast<int>(floorf(fminf(s.from.x, s.to.x) - margin)));
    int x1 = std::min(PAINT - 1, static_cast<int>(ceilf(fmaxf(s.from.x, s.to.x) + margin)));
    int y0 = std::max(0, static_cast<int>(floorf(fminf(s.from.y, s.to.y) - margin)));
    int y1 = std::min(PAINT - 1, static_cast<int>(ceilf(fmaxf(s.from.y, s.to.y) + margin)));
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            const Relief& under = relief[static_cast<size_t>(y) * PAINT + x];
            // Hair lies over the background and other hair, and only just over the edge of what it grows beside.
            if (under.material != BACKGROUND && !Furry(under.material) && under.height > s.height + 0.015f)
                continue;
            float rx = static_cast<float>(x) - s.from.x;
            float ry = static_cast<float>(y) - s.from.y;
            float along = (rx * axis.x + ry * axis.y) / length;
            if (along < -0.05f || along > 1.05f)
                continue;
            float t = Clamp(along, 0.0f, 1.0f);
            float across = rx * normal.x + ry * normal.y - s.bend * 4.0f * t * (1.0f - t);
            float halfWidth = s.width * 0.5f * (1.0f - 0.85f * t);
            float alpha = Clamp(halfWidth + 0.5f - fabsf(across), 0.0f, 1.0f) * s.opacity *
                          Smoothstep(-0.05f, 0.12f, along) * (1.0f - Smoothstep(0.85f, 1.05f, along));
            if (alpha <= 0.0f)
                continue;
            size_t at = static_cast<size_t>(y) * PAINT + x;
            canvas[at] = Lerp(canvas[at], Lerp(s.color, s.tipColor, t), alpha);
            coverage[at] = fmaxf(coverage[at], alpha);
        }
    }
}

void PaintHair()
{
    struct Coat {
        int count;
        float minimum;   // stroke length range in pixels
        float maximum;
        float width;
        float shade;     // the coat's brightness against the lit colour
        float opacity;
    };
    // Dark short undercoat, then the long banded guard hairs, then a few long strays over the outline.
    constexpr Coat COATS[3] = {{350000, 8.0f, 16.0f, 2.2f, 0.55f, 0.8f},
                               {450000, 16.0f, 38.0f, 1.3f, 1.0f, 0.85f},
                               {40000, 30.0f, 60.0f, 0.9f, 1.25f, 0.55f}};
    Rng rng(0xBAB00002u);
    std::vector<Stroke> strokes;
    for (const Coat& coat : COATS) {
        for (int i = 0; i < coat.count; i++) {
            int px = static_cast<int>(rng.Next() % PAINT);
            int py = static_cast<int>(rng.Next() % PAINT);
            const Relief& r = relief[static_cast<size_t>(py) * PAINT + px];
            if (!Furry(r.material) || ScarAmount(X(px), Y(py)) > 0.3f)
                continue;
            uint32_t seed = rng.Next();
            Vec2 flow = HairFlow(r.material, X(px), Y(py), seed);
            float length = rng.Range(coat.minimum, coat.maximum) * (r.material == FLEECE ? 0.35f : 1.0f);
            Stroke s;
            s.from = {static_cast<float>(px), static_cast<float>(py)};
            s.to = {s.from.x + flow.x * length, s.from.y + flow.y * length};
            s.bend = rng.Range(-2.5f, 2.5f);
            s.width = coat.width * rng.Range(0.8f, 1.3f);
            float band = rng.Uniform();
            float shade = coat.shade * (band < 0.3f ? 0.55f : (band < 0.85f ? 1.0f : 1.35f));
            Vec3 base = canvas[static_cast<size_t>(py) * PAINT + px] * shade;
            float light = lit[static_cast<size_t>(py) * PAINT + px];
            s.color = base * 0.7f;
            s.tipColor = base * (1.0f + 0.3f * light);
            s.opacity = coat.opacity;
            s.height = r.height;
            strokes.push_back(s);
        }
    }
    std::sort(strokes.begin(), strokes.end(), [](const Stroke& a, const Stroke& b) {
        return a.height < b.height;
    });
    for (const Stroke& s : strokes)
        PaintStroke(s);
    printf("portrait: %zu hair strokes\n", strokes.size());
}

// --- Grade

float Luma(const Vec3& c)
{
    return 0.299f * c.x + 0.587f * c.y + 0.114f * c.z;
}

float ToneCurve(float x)
{
    x = fmaxf(0.0f, x);
    float a = x * (2.51f * x + 0.03f);
    float b = x * (2.43f * x + 0.59f) + 0.14f;
    return Clamp(a / b, 0.0f, 1.0f);
}

Picture Finish(PaintMode mode)
{
    Picture picture;
    picture.colour.resize(static_cast<size_t>(SIZE) * SIZE);
    picture.alpha.resize(static_cast<size_t>(SIZE) * SIZE);
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            Vec3 c;
            float saturation = 0.0f;
            float cover = 0.0f;
            for (int k = 0; k < 4; k++) {
                int px = x * 2 + (k & 1);
                int py = y * 2 + (k >> 1);
                size_t at = static_cast<size_t>(py) * PAINT + px;
                c += canvas[at];
                const Relief& r = relief[at];
                saturation += r.material == BACKGROUND ? 0.4f : Describe(r, X(px), Y(py)).saturation;
                cover += coverage[at];
            }
            c = c * 0.25f;
            saturation *= 0.25f;
            if (mode == PaintMode::FINISHED) {
                float l = Luma(c);
                c = Lerp(Grey(l), c, saturation);
                c = Vec3(ToneCurve(c.x * 1.2f), ToneCurve(c.y * 1.2f), ToneCurve(c.z * 1.2f));
                float u = (static_cast<float>(x) + 0.5f) / SIZE - 0.5f;
                float v = (static_cast<float>(y) + 0.5f) / SIZE - 0.5f;
                c = c * (1.0f - Smoothstep(0.28f, 0.72f, sqrtf(u * u * 1.2f + v * v)));
                c += Grey((HashFloat(x, y, 7) - 0.5f) * 0.03f * (0.3f + l));
            }
            size_t at = static_cast<size_t>(y) * SIZE + x;
            picture.colour[at] = Vec3(Clamp(c.x, 0.0f, 1.0f), Clamp(c.y, 0.0f, 1.0f), Clamp(c.z, 0.0f, 1.0f));
            picture.alpha[at] = cover * 0.25f;
        }
    }
    return picture;
}

} // namespace

Picture Paint(PaintMode mode)
{
    ForEachRow([](int py) {
        for (int px = 0; px < PAINT; px++) {
            size_t at = static_cast<size_t>(py) * PAINT + px;
            relief[at] = Sculpt(X(px), Y(py));
            heights[at] = relief[at].height;
        }
    });
    ComputeOcclusion();
    ForEachRow([](int py) {
        for (int px = 0; px < PAINT; px++) {
            size_t at = static_cast<size_t>(py) * PAINT + px;
            lit[at] = relief[at].material == BACKGROUND ? 1.0f : Shadow(px, py);
        }
    });
    ForEachRow([mode](int py) {
        for (int px = 0; px < PAINT; px++) {
            size_t at = static_cast<size_t>(py) * PAINT + px;
            canvas[at] = Shade(px, py, mode);
            coverage[at] = relief[at].material == BACKGROUND ? 0.0f : 1.0f;
        }
    });
    if (mode == PaintMode::FINISHED)
        PaintHair();
    return Finish(mode);
}

} // namespace portrait
